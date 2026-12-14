/* srvconf.c - see srvconf.h. Platform-neutral stdio/string
 * code; the only outside calls are the server core's
 * tether_data_dir / tether_now_utc / tether_oneline, already
 * linked into the app (the same pattern as app/perms.c and
 * app/settings.c). The one platform seam is the CSPRNG at
 * the bottom (BCryptGenRandom on Windows, /dev/urandom on
 * the bench), mirroring settings.c's token mint. */

#include "srvconf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/core.h"

#define SRVCONF_FILE_MAX (1024 * 1024)

/* ---------- small helpers ---------- */

static void copy_str(char *dst, size_t dst_len, const char *src) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void join_path(char *out, size_t out_len, const char *dir,
                      const char *name) {
    /* '/' separators, as in app/perms.c: fopen accepts them
     * on Windows as well as POSIX. */
    size_t n = strlen(dir);
    if (n && dir[n - 1] == '/')
        snprintf(out, out_len, "%s%s", dir, name);
    else
        snprintf(out, out_len, "%s/%s", dir, name);
}

static void conf_path_in(const char *data_dir, char *out, size_t out_len) {
    join_path(out, out_len, data_dir, "tether.conf");
}

static void data_conf_path(char *out, size_t out_len) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    conf_path_in(dir, out, out_len);
}

/* Load a whole text file (NULL when missing/unreadable). */
static char *load_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(SRVCONF_FILE_MAX + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, SRVCONF_FILE_MAX, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

/* ---------- journal (app.journal, update.c's format) ----------
 * Facts only: a token write is recorded as a write, never
 * with the value. The listen values and the root count are
 * not secrets and are recorded plainly. */

static void srvconf_journal(const char *text) {
    char dir[TETHER_PATH_MAX];
    char path[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    join_path(path, sizeof path, dir, "app.journal");
    FILE *f = fopen(path, "a");
    if (!f) return;
    char now[32];
    tether_now_utc(now, sizeof now);
    char one[1024];
    tether_oneline(one, sizeof one, text, sizeof one - 1);
    fprintf(f, "%s\tsrvconf\t%s\n", now, one);
    fclose(f);
}

/* ---------- reading (mirrors server/core.c) ---------- */

/* One key=value line, server semantics: the key is the text
 * before the first '=' compared exactly (no leading-space
 * tolerance), the value has leading spaces/tabs skipped and
 * CR/LF stripped. Returns 1 when the line carries the key,
 * with *val pointing into a scratch copy the caller owns. */
static int line_key_value(const char *line, const char *key,
                          char *val, size_t val_len) {
    const char *eq = strchr(line, '=');
    if (!eq) return 0;
    size_t klen = (size_t)(eq - line);
    if (strlen(key) != klen || memcmp(line, key, klen) != 0)
        return 0;
    const char *v = eq + 1;
    while (*v == ' ' || *v == '\t') v++;
    copy_str(val, val_len, v);
    val[strcspn(val, "\r\n")] = '\0';
    return 1;
}

int srvconf_read_from(const char *conf_path, MtSrvConf *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    out->listen_enabled = 0;
    out->listen_port = TETHER_DEFAULT_LISTEN_PORT;
    if (!conf_path) return 1;
    FILE *f = fopen(conf_path, "r");
    if (!f) return 1; /* the defaults above */
    char line[SRVCONF_PATH_MAX + 512];
    char val[SRVCONF_PATH_MAX + 512];
    while (fgets(line, sizeof line, f)) {
        if (line_key_value(line, "pairing_token", val, sizeof val)) {
            /* Presence only: the value is never copied out. */
            out->token_set = val[0] != '\0';
        } else if (line_key_value(line, "listen", val, sizeof val)) {
            if (strcmp(val, "on") == 0) out->listen_enabled = 1;
            else if (strcmp(val, "off") == 0) out->listen_enabled = 0;
        } else if (line_key_value(line, "listen_port", val, sizeof val)) {
            int p = atoi(val);
            if (p > 0 && p < 65536) out->listen_port = p;
        } else if (line_key_value(line, "file_root", val, sizeof val)) {
            if (val[0] && out->file_root_count < SRVCONF_MAX_ROOTS) {
                copy_str(out->file_roots[out->file_root_count],
                         SRVCONF_PATH_MAX, val);
                out->file_root_count++;
            }
        }
    }
    fclose(f);
    return 1;
}

int srvconf_read(MtSrvConf *out) {
    char path[TETHER_PATH_MAX];
    data_conf_path(path, sizeof path);
    return srvconf_read_from(path, out);
}

/* ---------- the rewrite engine ----------
 * One pass over the file's lines, in perms_set_mode's
 * discipline: a line owned by the edit is replaced at its
 * first occurrence and dropped at later ones; every other
 * line is copied byte for byte (including its original
 * line ending). Sets not seen are appended at the end,
 * with a separating newline when the file's last line had
 * none, so an append can never merge into a previous line. */

typedef struct {
    int set_token;
    char token[SRVCONF_TOKEN_MAX + 1];
    int set_listen;
    int listen_on;
    int listen_port;
    int set_roots;
    const char *roots[SRVCONF_MAX_ROOTS];
    int root_count;
} SrvConfEdit;

/* The server's own starter text (server/core.c), used when
 * the file does not exist yet: the edit is applied to it
 * the same way, so a created file looks like the one the
 * server would have written, plus the owner's change. */
static const char k_starter[] =
    "# Muse Tether configuration. One key=value per line.\n"
    "# permission_mode: ask-first (default) or always-allow.\n"
    "# ask-first runs a gated call only when a pattern in\n"
    "# grants.txt matches its gate subject; anything else is\n"
    "# recorded in permission-requests.log and refused.\n"
    "# always-allow is the owner's own trust choice.\n"
    "permission_mode=ask-first\n"
    "# file_root: a directory the file tools may touch.\n"
    "# Repeat the line for more roots. None configured\n"
    "# means the file tools refuse every call.\n"
    "# build.<name>=<command line>: a named build the\n"
    "# run_build tool may run, e.g. build.app=build.bat\n"
    "# browser_downloads_root=<dir>: where the browser\n"
    "# downloads files (F-13). It joins the file roots\n"
    "# above, so list_dir/read_file reach downloads.\n"
    "# browser_exe=<path>: the browser program the\n"
    "# browser_open tool launches (F-11).\n"
    "# browser_profile.<name>=<user-data dir>: a named\n"
    "# browser profile (F-12), isolated per name.\n"
    "# listen=off (default) or on: the tailnet listener.\n"
    "# It binds the machine's Tailscale address only and\n"
    "# requires pairing_token below (no spaces in it).\n"
    "listen=off\n"
    "# pairing_token=\n";

/* 1 when the line (content span, no '\n') begins with the
 * exact prefix. The server compares the key exactly from
 * column 0, so a column-0 prefix match is its semantics. */
static int line_starts(const char *line, size_t len, const char *prefix) {
    size_t pl = strlen(prefix);
    return len >= pl && memcmp(line, prefix, pl) == 0;
}

static int conf_apply_edit(const char *conf_path, const SrvConfEdit *edit) {
    if (!conf_path || !edit) return 0;
    size_t len = 0;
    char *buf = load_file(conf_path, &len);
    const char *src = buf ? buf : k_starter;
    size_t src_len = buf ? len : strlen(k_starter);
    FILE *f = fopen(conf_path, "wb");
    if (!f) { free(buf); return 0; }
    int token_done = 0, listen_done = 0, port_done = 0, roots_done = 0;
    int wrote_any = 0, last_nl = 1;
    size_t pos = 0;
    while (pos < src_len) {
        size_t start = pos;
        while (pos < src_len && src[pos] != '\n') pos++;
        size_t content_end = pos;
        if (content_end > start && src[content_end - 1] == '\r')
            content_end--;
        if (pos < src_len) pos++; /* consume the '\n' */
        size_t clen = content_end - start;
        const char *line = src + start;
        int drop = 0;
        if (edit->set_token &&
            line_starts(line, clen, "pairing_token=")) {
            if (!token_done) {
                fprintf(f, "pairing_token=%s\n", edit->token);
                token_done = 1;
                wrote_any = 1; last_nl = 1;
            }
            drop = 1;
        } else if (edit->set_listen &&
                   line_starts(line, clen, "listen=")) {
            if (!listen_done) {
                fprintf(f, "listen=%s\n", edit->listen_on ? "on" : "off");
                listen_done = 1;
                wrote_any = 1; last_nl = 1;
            }
            drop = 1;
        } else if (edit->set_listen &&
                   line_starts(line, clen, "listen_port=")) {
            if (!port_done) {
                fprintf(f, "listen_port=%d\n", edit->listen_port);
                port_done = 1;
                wrote_any = 1; last_nl = 1;
            }
            drop = 1;
        } else if (edit->set_roots &&
                   line_starts(line, clen, "file_root=")) {
            if (!roots_done) {
                for (int i = 0; i < edit->root_count; i++)
                    fprintf(f, "file_root=%s\n", edit->roots[i]);
                roots_done = 1;
                wrote_any = 1; last_nl = 1;
            }
            drop = 1;
        }
        if (!drop) {
            size_t span = pos - start;
            if (span) {
                fwrite(line, 1, span, f);
                wrote_any = 1;
                last_nl = src[pos - 1] == '\n';
            }
        }
    }
    /* Append whatever the file did not already carry. */
    if ((edit->set_token && !token_done) ||
        (edit->set_listen && (!listen_done || !port_done)) ||
        (edit->set_roots && !roots_done)) {
        if (wrote_any && !last_nl) fputc('\n', f);
        if (edit->set_token && !token_done)
            fprintf(f, "pairing_token=%s\n", edit->token);
        if (edit->set_listen && !listen_done)
            fprintf(f, "listen=%s\n", edit->listen_on ? "on" : "off");
        if (edit->set_listen && !port_done)
            fprintf(f, "listen_port=%d\n", edit->listen_port);
        if (edit->set_roots && !roots_done)
            for (int i = 0; i < edit->root_count; i++)
                fprintf(f, "file_root=%s\n", edit->roots[i]);
    }
    int ok = fclose(f) == 0;
    free(buf);
    return ok;
}

/* ---------- token write paths ---------- */

/* Trim surrounding whitespace into out; 1 when the result
 * is a usable token (srvconf_token_valid's rules). */
static int token_clean(const char *value, char *out, size_t out_len) {
    if (!value || !out || out_len == 0) return 0;
    while (*value == ' ' || *value == '\t' || *value == '\r' ||
           *value == '\n')
        value++;
    size_t n = strlen(value);
    while (n > 0 && (value[n - 1] == ' ' || value[n - 1] == '\t' ||
                     value[n - 1] == '\r' || value[n - 1] == '\n'))
        n--;
    if (n == 0 || n > SRVCONF_TOKEN_MAX || n + 1 > out_len) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c <= ' ' || c == 0x7F) return 0;
    }
    memcpy(out, value, n);
    out[n] = '\0';
    return 1;
}

int srvconf_token_valid(const char *value) {
    char clean[SRVCONF_TOKEN_MAX + 1];
    return token_clean(value, clean, sizeof clean);
}

int srvconf_write_token_from(const char *conf_path, const char *token) {
    SrvConfEdit edit;
    memset(&edit, 0, sizeof edit);
    if (!token_clean(token, edit.token, sizeof edit.token)) return 0;
    edit.set_token = 1;
    return conf_apply_edit(conf_path, &edit);
}

int srvconf_write_token(const char *token) {
    char path[TETHER_PATH_MAX];
    data_conf_path(path, sizeof path);
    if (!srvconf_write_token_from(path, token)) return 0;
    srvconf_journal("server pairing token written to tether.conf "
                    "(the value is not recorded here)");
    return 1;
}

/* ---------- listen write path ---------- */

int srvconf_write_listen_from(const char *conf_path,
                              int enabled, int port) {
    if (port < 1 || port > 65535) return 0;
    SrvConfEdit edit;
    memset(&edit, 0, sizeof edit);
    edit.set_listen = 1;
    edit.listen_on = enabled ? 1 : 0;
    edit.listen_port = port;
    return conf_apply_edit(conf_path, &edit);
}

int srvconf_write_listen(int enabled, int port) {
    char path[TETHER_PATH_MAX];
    data_conf_path(path, sizeof path);
    if (!srvconf_write_listen_from(path, enabled, port)) return 0;
    char msg[128];
    snprintf(msg, sizeof msg,
             "server listener settings written to tether.conf: "
             "listen=%s, listen_port=%d",
             enabled ? "on" : "off", port);
    srvconf_journal(msg);
    return 1;
}

/* ---------- file roots write path ---------- */

int srvconf_write_roots_from(const char *conf_path,
                             const char *const *roots, int count) {
    if (count < 0 || count > SRVCONF_MAX_ROOTS) return 0;
    if (count > 0 && !roots) return 0;
    SrvConfEdit edit;
    memset(&edit, 0, sizeof edit);
    edit.set_roots = 1;
    edit.root_count = count;
    for (int i = 0; i < count; i++) {
        const char *r = roots[i];
        if (!r || !*r || strlen(r) >= SRVCONF_PATH_MAX) return 0;
        for (const unsigned char *p = (const unsigned char *)r; *p; p++)
            if (*p < ' ' || *p == 0x7F) return 0;
        edit.roots[i] = r;
    }
    return conf_apply_edit(conf_path, &edit);
}

int srvconf_write_roots(const char *const *roots, int count) {
    char path[TETHER_PATH_MAX];
    data_conf_path(path, sizeof path);
    if (!srvconf_write_roots_from(path, roots, count)) return 0;
    char msg[128];
    snprintf(msg, sizeof msg,
             "server file roots written to tether.conf: %d root(s)",
             count);
    srvconf_journal(msg);
    return 1;
}

/* ---------- the mint (platform seam: the CSPRNG) ---------- */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h> /* BCryptGenRandom: the token CSPRNG */

static int srvconf_random_bytes(unsigned char *buf, size_t len) {
    if (!buf || len == 0) return 0;
    return BCryptGenRandom(NULL, buf, (ULONG)len,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}
#else
static int srvconf_random_bytes(unsigned char *buf, size_t len) {
    if (!buf || len == 0) return 0;
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return 0;
    size_t got = fread(buf, 1, len, f);
    fclose(f);
    return got == len;
}
#endif /* _WIN32 */

int srvconf_mint_token_in(const char *data_dir,
                          char *out_hex, size_t out_len) {
    if (!data_dir || !*data_dir) return 0;
    if (!out_hex || out_len < SRVCONF_TOKEN_HEX_LEN + 1) return 0;
    unsigned char raw[16];
    if (!srvconf_random_bytes(raw, sizeof raw)) return 0;
    static const char hexd[] = "0123456789abcdef";
    char hex[SRVCONF_TOKEN_HEX_LEN + 1];
    for (int i = 0; i < 16; i++) {
        hex[i * 2] = hexd[raw[i] >> 4];
        hex[i * 2 + 1] = hexd[raw[i] & 0x0F];
    }
    hex[SRVCONF_TOKEN_HEX_LEN] = '\0';
    char path[TETHER_PATH_MAX];
    conf_path_in(data_dir, path, sizeof path);
    if (!srvconf_write_token_from(path, hex)) return 0;
    copy_str(out_hex, out_len, hex);
    return 1;
}

int srvconf_mint_token(char *out_hex, size_t out_len) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    if (!srvconf_mint_token_in(dir, out_hex, out_len)) return 0;
    srvconf_journal("server pairing token generated and written "
                    "to tether.conf (the value is not recorded "
                    "here)");
    return 1;
}
