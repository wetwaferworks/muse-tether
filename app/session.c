/* session.c - see session.h. */

#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#endif

#include "session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "config.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

#define PATH_BUF 1024
#define LINE_BUF 65536

static char g_override_dir[448] = "";

/* Id validation: session ids become file names, so they must never
 * carry a path separator or a parent reference. */
static int id_valid(const char *id) {
    if (!id || !*id) return 0;
    if (strstr(id, "..")) return 0;
    for (const char *p = id; *p; p++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return 0;
    }
    return 1;
}

static void data_dir(char *out, size_t out_len) {
    if (g_override_dir[0]) {
        snprintf(out, out_len, "%s", g_override_dir);
        return;
    }
    const char *env = getenv("MUSE_TETHER_HOME");
    if (env && *env) {
        snprintf(out, out_len, "%s", env);
        return;
    }
#ifdef _WIN32
    const char *local = getenv("LOCALAPPDATA");
    if (local && *local) {
        snprintf(out, out_len, "%s\\MuseTether", local);
        return;
    }
    snprintf(out, out_len, "%s", "C:\\MuseTether");
#else
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(out, out_len, "%s/.muse-tether", home);
        return;
    }
    snprintf(out, out_len, "%s", ".muse-tether");
#endif
}

static void make_one_dir(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0700);
#endif
}

/* Ensure <data dir>/sessions/ exists; write its path into out. */
static int sessions_dir(char *out, size_t out_len) {
    char base[512];
    data_dir(base, sizeof base);
    make_one_dir(base);
#ifdef _WIN32
    int n = snprintf(out, out_len, "%s\\sessions", base);
#else
    int n = snprintf(out, out_len, "%s/sessions", base);
#endif
    if (n < 0 || (size_t)n >= out_len) return 0;
    make_one_dir(out);
    return 1;
}

static void session_path(const char *id, char *out, size_t out_len) {
    char dir[512];
    sessions_dir(dir, sizeof dir);
#ifdef _WIN32
    snprintf(out, out_len, "%s\\%s.jsonl", dir, id);
#else
    snprintf(out, out_len, "%s/%s.jsonl", dir, id);
#endif
}

static void now_utc(char *out, size_t out_len) {
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    strftime(out, out_len, "%Y-%m-%dT%H:%M:%SZ", &tmv);
}

/* ---------- JSON string writing ---------- */

static void write_json_string(FILE *f, const char *s) {
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        unsigned char c = *p;
        switch (c) {
            case '"': fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            case '\b': fputs("\\b", f); break;
            case '\f': fputs("\\f", f); break;
            default:
                if (c < 0x20) fprintf(f, "\\u%04x", c);
                else fputc(c, f);
                break;
        }
    }
    fputc('"', f);
}

/* ---------- minimal JSON string-field reading ----------
 * The session files are written by write_json_string above (and by
 * Area C's image references, plain names). The reader extracts one
 * named string field from a line, unescaping the standard escapes.
 * It is deliberately small: this is a store, not a JSON library. */

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Append one Unicode code point (from \uXXXX, no surrogate pairing:
 * lone halves become U+FFFD) as UTF-8. */
static void put_utf8(char *out, size_t cap, size_t *len, unsigned cp) {
    char enc[4];
    int n;
    if (cp < 0x80) { enc[0] = (char)cp; n = 1; }
    else if (cp < 0x800) {
        enc[0] = (char)(0xC0 | (cp >> 6));
        enc[1] = (char)(0x80 | (cp & 0x3F)); n = 2;
    } else {
        enc[0] = (char)(0xE0 | (cp >> 12));
        enc[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        enc[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    }
    for (int i = 0; i < n && *len + 1 < cap; i++) out[(*len)++] = enc[i];
}

/* Extract "key":"value" into out. Returns 1 when found. */
static int json_field(const char *line, const char *key,
                      char *out, size_t out_len) {
    if (out_len) out[0] = '\0';
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(line, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') return 0;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return 0;
    p++;
    size_t len = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            char e = *p++;
            switch (e) {
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case '/': c = '/'; break;
                case '\\': c = '\\'; break;
                case '"': c = '"'; break;
                case 'u': {
                    unsigned cp = 0;
                    int ok = 1;
                    for (int i = 0; i < 4; i++) {
                        int h = p[i] ? hexval(p[i]) : -1;
                        if (h < 0) { ok = 0; break; }
                        cp = cp * 16u + (unsigned)h;
                    }
                    if (ok) {
                        p += 4;
                        if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
                        put_utf8(out, out_len, &len, cp);
                    } else {
                        c = '?';
                    }
                    continue;
                }
                default: c = e; break;
            }
        }
        if (len + 1 < out_len) out[len++] = c;
    }
    if (out_len) out[len < out_len ? len : out_len - 1] = '\0';
    return 1;
}

/* Heap variant for the (unbounded) text field. */
static char *json_field_heap(const char *line, const char *key) {
    size_t cap = strlen(line) + 1;
    char *buf = (char *)malloc(cap ? cap : 1);
    if (!buf) return NULL;
    if (!json_field(line, key, buf, cap)) {
        buf[0] = '\0';
    }
    return buf;
}

/* ---------- append ---------- */

int mt_session_append(const char *id, const char *role,
                      const char *label, const char *text,
                      const char *image) {
    if (!id_valid(id)) return 0;
    char path[PATH_BUF];
    session_path(id, path, sizeof path);
    FILE *f = fopen(path, "ab");
    if (!f) return 0;
    char ts[32];
    now_utc(ts, sizeof ts);
    fputs("{\"ts\":", f);
    write_json_string(f, ts);
    fputs(",\"role\":", f);
    write_json_string(f, role ? role : "");
    fputs(",\"label\":", f);
    write_json_string(f, label ? label : "");
    fputs(",\"text\":", f);
    write_json_string(f, text ? text : "");
    fputs(",\"image\":", f);
    write_json_string(f, image ? image : "");
    fputs("}\n", f);
    int ok = fclose(f) == 0;
    return ok;
}

/* ---------- create ---------- */

int mt_session_create(char *out_id, size_t out_len) {
    if (!out_id || out_len < 32) return 0;
    char ts[32];
    now_utc(ts, sizeof ts);
    /* ts is YYYY-MM-DDTHH:MM:SSZ; the id stamp is yyyymmdd-hhmmss. */
    char stamp[32];
    snprintf(stamp, sizeof stamp, "%.4s%.2s%.2s-%.2s%.2s%.2s",
             ts, ts + 5, ts + 8, ts + 11, ts + 14, ts + 17);
    for (int attempt = 0; attempt < 100; attempt++) {
        char id[64];
        if (attempt == 0)
            snprintf(id, sizeof id, "%s-new-session", stamp);
        else
            snprintf(id, sizeof id, "%s-new-session-%d", stamp, attempt + 1);
        char path[PATH_BUF];
        session_path(id, path, sizeof path);
        FILE *probe = fopen(path, "rb");
        if (probe) { fclose(probe); continue; }
        FILE *f = fopen(path, "wb");
        if (!f) return 0;
        fclose(f);
        snprintf(out_id, out_len, "%s", id);
        /* The store keeps the active id in the app config, through
         * the single config pen (section 8). Best effort: a config
         * failure does not uncreate the session. */
        mt_config_set("active_session", id);
        return 1;
    }
    return 0;
}

/* ---------- load / free ---------- */

int mt_session_load(const char *id, MtSessionTurn **out, int *count) {
    if (!out || !count) return 0;
    *out = NULL;
    *count = 0;
    if (!id_valid(id)) return 0;
    char path[PATH_BUF];
    session_path(id, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    MtSessionTurn *turns = NULL;
    int n = 0, cap = 0;
    char *line = (char *)malloc(LINE_BUF);
    if (!line) { fclose(f); return 0; }
    while (fgets(line, LINE_BUF, f)) {
        if (!strchr(line, '{')) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            MtSessionTurn *next =
                (MtSessionTurn *)realloc(turns, (size_t)cap * sizeof *turns);
            if (!next) break;
            turns = next;
        }
        MtSessionTurn *t = &turns[n];
        memset(t, 0, sizeof *t);
        json_field(line, "role", t->role, sizeof t->role);
        json_field(line, "label", t->label, sizeof t->label);
        json_field(line, "image", t->image, sizeof t->image);
        t->text = json_field_heap(line, "text");
        if (!t->text) t->text = json_field_heap("", "text");
        n++;
    }
    free(line);
    fclose(f);
    *out = turns;
    *count = n;
    return 1;
}

void mt_session_free(MtSessionTurn *turns, int count) {
    if (!turns) return;
    for (int i = 0; i < count; i++) free(turns[i].text);
    free(turns);
}

/* ---------- list ---------- */

static int cmp_info_desc(const void *a, const void *b) {
    const MtSessionInfo *x = (const MtSessionInfo *)a;
    const MtSessionInfo *y = (const MtSessionInfo *)b;
    int c = strcmp(y->updated, x->updated);
    if (c) return c;
    return strcmp(y->id, x->id);
}

static void fill_info(const char *id, MtSessionInfo *info) {
    memset(info, 0, sizeof *info);
    snprintf(info->id, sizeof info->id, "%s", id);
    snprintf(info->title, sizeof info->title, "%s", "New session");
    MtSessionTurn *turns = NULL;
    int count = 0;
    if (!mt_session_load(id, &turns, &count)) return;
    info->turns = count;
    /* updated: the ts of the last turn, re-read from the file. */
    char path[PATH_BUF];
    session_path(id, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (f) {
        char *line = (char *)malloc(LINE_BUF);
        if (line) {
            while (fgets(line, LINE_BUF, f)) {
                char ts[32];
                if (json_field(line, "ts", ts, sizeof ts) && ts[0])
                    snprintf(info->updated, sizeof info->updated, "%s", ts);
            }
            free(line);
        }
        fclose(f);
    }
    for (int i = 0; i < count; i++) {
        if (strcmp(turns[i].role, "user") == 0 && turns[i].text) {
            /* Title: first user line, first line of it, trimmed. */
            char title[96];
            size_t len = 0;
            const char *p = turns[i].text;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            while (*p && *p != '\n' && *p != '\r' && len + 1 < sizeof title)
                title[len++] = *p++;
            while (len > 0 && (title[len - 1] == ' ' || title[len - 1] == '\t'))
                len--;
            title[len] = '\0';
            if (len) snprintf(info->title, sizeof info->title, "%s", title);
            break;
        }
    }
    mt_session_free(turns, count);
}

int mt_session_list(MtSessionInfo *out, int max) {
    if (!out || max <= 0) return 0;
    char dir[PATH_BUF];
    if (!sessions_dir(dir, sizeof dir)) return 0;
    MtSessionInfo *all = NULL;
    int n = 0, cap = 0;
#ifdef _WIN32
    char pat[PATH_BUF];
    snprintf(pat, sizeof pat, "%s\\*.jsonl", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        const char *name = fd.cFileName;
        size_t len = strlen(name);
        if (len <= 6) continue;
        char id[64];
        if (len - 6 >= sizeof id) continue;
        memcpy(id, name, len - 6);
        id[len - 6] = '\0';
        if (!id_valid(id)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            MtSessionInfo *next =
                (MtSessionInfo *)realloc(all, (size_t)cap * sizeof *all);
            if (!next) break;
            all = next;
        }
        fill_info(id, &all[n]);
        n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        size_t len = strlen(name);
        if (len <= 6 || strcmp(name + len - 6, ".jsonl") != 0) continue;
        char id[64];
        if (len - 6 >= sizeof id) continue;
        memcpy(id, name, len - 6);
        id[len - 6] = '\0';
        if (!id_valid(id)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            MtSessionInfo *next =
                (MtSessionInfo *)realloc(all, (size_t)cap * sizeof *all);
            if (!next) break;
            all = next;
        }
        fill_info(id, &all[n]);
        n++;
    }
    closedir(d);
#endif
    if (n > 1) qsort(all, (size_t)n, sizeof *all, cmp_info_desc);
    int take = n < max ? n : max;
    memcpy(out, all, (size_t)take * sizeof *out);
    free(all);
    return take;
}

void mt_session_set_data_dir_for_test(const char *dir) {
    if (dir) snprintf(g_override_dir, sizeof g_override_dir, "%s", dir);
    else g_override_dir[0] = '\0';
}
