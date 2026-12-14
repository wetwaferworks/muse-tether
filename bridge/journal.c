#define _POSIX_C_SOURCE 200809L
/* journal.c - see journal.h. */
#include "journal.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../server/json.h"

static char g_journal_path[BRIDGE_PATH_MAX];

void journal_set_config(const BridgeConfig *cfg) {
    snprintf(g_journal_path, sizeof g_journal_path, "%s", cfg->journal_path);
}

void bridge_now_utc(char *out, size_t out_len) {
    time_t t = time(NULL);
    struct tm tmv;
    gmtime_r(&t, &tmv);
    strftime(out, out_len, "%Y-%m-%dT%H:%M:%SZ", &tmv);
}

void bridge_oneline(char *dst, size_t dst_len, const char *src, size_t max_len) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n > max_len) n = max_len;
    size_t w = 0;
    for (size_t i = 0; i < n && w + 1 < dst_len; i++)
        dst[w++] = (src[i] == '\n' || src[i] == '\r' || src[i] == '\t') ? ' ' : src[i];
    dst[w] = '\0';
}

void bridge_journalf(const char *fmt, ...) {
    if (!g_journal_path[0]) return;
    FILE *f = fopen(g_journal_path, "a");
    if (!f) return;
    char ts[32];
    bridge_now_utc(ts, sizeof ts);
    fprintf(f, "%s ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f); /* append-and-flush per event: fclose flushes */
}

/* Session ids come from the app's store (section 3.8); keep them
 * to a safe filename alphabet before using one as a path. */
static int session_id_safe(const char *id) {
    if (!id || !*id) return 0;
    for (const char *p = id; *p; p++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
            return 0;
    }
    return strstr(id, "..") == NULL;
}

void conv_journal_path(const BridgeConfig *cfg, const char *session_id, char *out, size_t out_len) {
    if (!session_id_safe(session_id)) { if (out_len) out[0] = '\0'; return; }
    snprintf(out, out_len, "%s/%s.jsonl", cfg->chat_journal_dir, session_id);
}

int conv_journal_exists(const BridgeConfig *cfg, const char *session_id) {
    char path[BRIDGE_PATH_MAX];
    conv_journal_path(cfg, session_id, path, sizeof path);
    if (!path[0]) return 0;
    FILE *f = fopen(path, "r");
    if (f) { fclose(f); return 1; }
    return 0;
}

int conv_journal_append(const BridgeConfig *cfg, const char *session_id,
                        const char *role, const char *label, const char *text) {
    char path[BRIDGE_PATH_MAX];
    conv_journal_path(cfg, session_id, path, sizeof path);
    if (!path[0]) return 0;
    FILE *f = fopen(path, "a");
    if (!f) return 0;
    char ts[32];
    bridge_now_utc(ts, sizeof ts);
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ts\":");
    sb_put_json_string(&sb, ts);
    sb_puts(&sb, ",\"role\":");
    sb_put_json_string(&sb, role ? role : "");
    sb_puts(&sb, ",\"label\":");
    sb_put_json_string(&sb, label ? label : "");
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text ? text : "");
    sb_puts(&sb, ",\"image\":\"\"}");
    if (sb.buf) { fputs(sb.buf, f); fputc('\n', f); }
    sb_free(&sb);
    fclose(f);
    return 1;
}

char *conv_journal_transcript(const BridgeConfig *cfg, const char *session_id, int *truncated) {
    if (truncated) *truncated = 0;
    char path[BRIDGE_PATH_MAX];
    conv_journal_path(cfg, session_id, path, sizeof path);
    StrBuf out;
    sb_init(&out);
    if (!path[0]) { return out.buf ? out.buf : strdup(""); }
    FILE *f = fopen(path, "r");
    if (!f) { return out.buf ? out.buf : strdup(""); }
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) >= 0) {
        char err[64];
        Json *j = json_parse(line, err, sizeof err);
        if (!j) continue;
        const char *role = json_get_string(j, "role", "");
        const char *text = json_get_string(j, "text", "");
        const char *label = json_get_string(j, "label", "");
        sb_printf(&out, "%s: ", role[0] ? role : "turn");
        if (label && *label) sb_printf(&out, "[%s] ", label);
        sb_puts(&out, text ? text : "");
        sb_putc(&out, '\n');
        json_free(j);
    }
    free(line);
    fclose(f);
    if (!out.buf) return strdup("");
    const size_t capb = 128 * 1024;
    if (out.len > capb) {
        if (truncated) *truncated = 1;
        char *tail = strdup(out.buf + (out.len - capb));
        sb_free(&out);
        return tail;
    }
    /* Hand ownership of the buffer to the caller. */
    char *r = out.buf;
    out.buf = NULL;
    sb_free(&out);
    return r;
}

int conv_journal_list_sessions(const BridgeConfig *cfg, char (*ids)[128], int max) {
    DIR *d = opendir(cfg->chat_journal_dir);
    if (!d) return 0;
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && count < max) {
        const char *name = e->d_name;
        size_t len = strlen(name);
        if (len > 6 && strcmp(name + len - 6, ".jsonl") == 0) {
            snprintf(ids[count], 128, "%.*s", (int)(len - 6), name);
            count++;
        }
    }
    closedir(d);
    return count;
}
