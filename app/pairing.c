/* pairing.c - see pairing.h. Platform-neutral stdio; the only
 * outside calls are the server core's tether_data_dir /
 * tether_now_utc / tether_oneline, already linked into the app
 * (the same pattern as app/perms.c). */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif

#include "pairing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../server/core.h"

#define PAIRING_FILE_MAX 65536

/* ---------- paths and state ---------- */

static char g_request_path[TETHER_PATH_MAX];
static char g_decision_path[TETHER_PATH_MAX];
static char g_journal_path[TETHER_PATH_MAX];
static int g_ready = 0;

static MtPairRequest g_current;
static int g_have_current = 0;
static char g_last_key[MT_PAIR_KEY_BUF] = "";

static void join(char *out, size_t out_len, const char *dir,
                 const char *name) {
    /* '/' separators, as in app/perms.c: fopen accepts them on
     * Windows as well as POSIX. */
    size_t n = strlen(dir);
    if (n && dir[n - 1] == '/')
        snprintf(out, out_len, "%s%s", dir, name);
    else
        snprintf(out, out_len, "%s/%s", dir, name);
}

void pairing_data_path(char *out, size_t out_len, const char *name) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    join(out, out_len, dir, name ? name : "");
}

static void resolve_paths(void) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    join(g_request_path, sizeof g_request_path, dir,
         "pairing-request.txt");
    join(g_decision_path, sizeof g_decision_path, dir,
         "pairing-decision.txt");
    join(g_journal_path, sizeof g_journal_path, dir, "app.journal");
    g_ready = 1;
}

/* ---------- journal (app.journal, update.c's format) ------- */

static void pairing_journal(const char *text) {
    if (!g_ready) resolve_paths();
    FILE *f = fopen(g_journal_path, "a");
    if (!f) return;
    char now[32];
    tether_now_utc(now, sizeof now);
    char one[1024];
    tether_oneline(one, sizeof one, text, sizeof one - 1);
    fprintf(f, "%s\tpairing\t%s\n", now, one);
    fclose(f);
}

/* ---------- small helpers ---------- */

static void copy_str(char *dst, size_t dst_len, const char *src) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static char *load_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(PAIRING_FILE_MAX + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, PAIRING_FILE_MAX, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

/* One key=value line's value in a record buffer. Returns 1 and
 * copies the value when the key is present. */
static int record_value(const char *text, const char *key,
                        char *out, size_t out_len) {
    size_t klen = strlen(key);
    const char *p = text;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        if (linelen > klen && strncmp(p, key, klen) == 0 &&
            p[klen] == '=') {
            size_t vlen = linelen - klen - 1;
            if (vlen && p[klen + vlen] == '\r') vlen--;
            if (vlen >= out_len) vlen = out_len - 1;
            memcpy(out, p + klen + 1, vlen);
            out[vlen] = '\0';
            return 1;
        }
        p = eol ? eol + 1 : NULL;
    }
    return 0;
}

/* ---------- parsing and card text ---------- */

int pairing_parse_request(const char *text, MtPairRequest *out) {
    if (!text || !out) return 0;
    memset(out, 0, sizeof *out);
    char expires_text[32];
    if (!record_value(text, "peer", out->peer, sizeof out->peer))
        return 0;
    if (!record_value(text, "code", out->code, sizeof out->code))
        return 0;
    if (strlen(out->code) != 6) return 0;
    for (int i = 0; i < 6; i++)
        if (out->code[i] < '0' || out->code[i] > '9') return 0;
    if (!record_value(text, "expires", expires_text,
                      sizeof expires_text))
        return 0;
    out->expires_epoch = strtoll(expires_text, NULL, 10);
    if (out->expires_epoch <= 0) return 0;
    record_value(text, "client", out->client, sizeof out->client);
    record_value(text, "requested", out->requested,
                 sizeof out->requested);
    snprintf(out->key, sizeof out->key, "%s|%s|%s",
             out->requested, out->peer, out->code);
    return 1;
}

void pairing_format_card(const MtPairRequest *req,
                         char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    if (!req) { out[0] = '\0'; return; }
    char expiry[32] = "";
    if (req->expires_epoch > 0) {
        time_t t = (time_t)req->expires_epoch;
        struct tm tmv;
#ifdef _WIN32
        gmtime_s(&tmv, &t);
#else
        gmtime_r(&t, &tmv);
#endif
        strftime(expiry, sizeof expiry, "%Y-%m-%dT%H:%M:%SZ", &tmv);
    }
    if (req->client[0]) {
        snprintf(out, out_len,
                 "A client is asking to pair with this server.\n"
                 "Client: %s, at %s\n"
                 "Pairing code: %s\n\n"
                 "Compare the code with the one the client shows "
                 "on its screen. Approve only when the two codes "
                 "match and you are the one pairing this client. "
                 "Approving hands that client a credential of its "
                 "own over its connection; nothing is typed or "
                 "read aloud, and the pairing token is not "
                 "shared. Deny if you did not start this.\n"
                 "This request expires at %s.",
                 req->client, req->peer, req->code, expiry);
    } else {
        snprintf(out, out_len,
                 "A client is asking to pair with this server.\n"
                 "Client address: %s\n"
                 "Pairing code: %s\n\n"
                 "Compare the code with the one the client shows "
                 "on its screen. Approve only when the two codes "
                 "match and you are the one pairing this client. "
                 "Approving hands that client a credential of its "
                 "own over its connection; nothing is typed or "
                 "read aloud, and the pairing token is not "
                 "shared. Deny if you did not start this.\n"
                 "This request expires at %s.",
                 req->peer, req->code, expiry);
    }
}

/* ---------- lifecycle and polling ---------- */

static int current_live(void) {
    if (!g_have_current) return 0;
    if (g_current.expires_epoch > 0 &&
        (long long)time(NULL) > g_current.expires_epoch)
        return 0;
    return 1;
}

int pairing_poll(void) {
    if (!g_ready) resolve_paths();
    char *text = load_file(g_request_path);
    if (!text) {
        g_have_current = 0;
        return 0;
    }
    MtPairRequest parsed;
    if (!pairing_parse_request(text, &parsed)) {
        free(text);
        g_have_current = 0;
        return 0;
    }
    free(text);
    int is_new = strcmp(parsed.key, g_last_key) != 0;
    g_current = parsed;
    g_have_current = 1;
    if (is_new) {
        copy_str(g_last_key, sizeof g_last_key, parsed.key);
        return current_live() ? 1 : 0;
    }
    return 0;
}

const MtPairRequest *pairing_current(void) {
    if (!current_live()) return NULL;
    return &g_current;
}

/* Write the decision file: the decision and the exact code the
 * card displayed. The server consumes and removes the file. */
static int write_decision(const char *decision, const char *code) {
    if (!g_ready) resolve_paths();
    FILE *f = fopen(g_decision_path, "w");
    if (!f) return 0;
    fprintf(f, "decision=%s\ncode=%s\n", decision, code);
    fclose(f);
    return 1;
}

int pairing_approve(void) {
    const MtPairRequest *req = pairing_current();
    if (!req) return 0;
    MtPairRequest copy = *req; /* the write may outlive a poll */
    if (!write_decision("approve", copy.code)) return 0;
    char msg[256];
    snprintf(msg, sizeof msg,
             "pairing approved for %s; the credential was "
             "delivered by the server over the client's "
             "connection (no value is recorded here)",
             copy.peer);
    pairing_journal(msg);
    return 1;
}

int pairing_deny(void) {
    const MtPairRequest *req = pairing_current();
    if (!req) return 0;
    MtPairRequest copy = *req;
    if (!write_decision("deny", copy.code)) return 0;
    char msg[256];
    snprintf(msg, sizeof msg, "pairing denied for %s", copy.peer);
    pairing_journal(msg);
    return 1;
}
