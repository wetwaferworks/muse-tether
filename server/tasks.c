/* tasks.c - see tasks.h. The store is plain files folded on
 * every read (the bridge journal's discipline, no database);
 * the tool layer follows the house shape the other areas keep:
 * build the gate subject, check the gate, then act, with the
 * standard permission text on a refusal. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "tasks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#define TASK_FOLD_CAP (8 * 1024 * 1024) /* one task.jsonl, read cap */
#define TASK_THREAD_RENDER_CAP (256 * 1024)
#define TASK_DISPATCH_DEFAULT_MS 300000 /* run_build's default */

/* ---------------- path and directory helpers ---------------- */

static void join2(char *out, size_t out_len, const char *a,
                  const char *b) {
    /* core.c's join_path shape. */
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    size_t dlen = strlen(a);
    if (dlen && a[dlen - 1] == sep)
        snprintf(out, out_len, "%s%s", a, b);
    else
        snprintf(out, out_len, "%s%c%s", a, sep, b);
}

static void tasks_root(const char *data_dir, char *out,
                       size_t out_len) {
    join2(out, out_len, data_dir, "tasks");
}

static void task_dir(const char *data_dir, const char *code,
                     char *out, size_t out_len) {
    char root[TETHER_PATH_MAX];
    tasks_root(data_dir, root, sizeof root);
    join2(out, out_len, root, code);
}

static void task_log_path(const char *data_dir, const char *code,
                          char *out, size_t out_len) {
    char dir[TETHER_PATH_MAX];
    task_dir(data_dir, code, dir, sizeof dir);
    join2(out, out_len, dir, "task.jsonl");
}

static void task_attach_dir(const char *data_dir, const char *code,
                            char *out, size_t out_len) {
    char dir[TETHER_PATH_MAX];
    task_dir(data_dir, code, dir, sizeof dir);
    join2(out, out_len, dir, "attachments");
}

static void make_dir(const char *path) {
#ifdef _WIN32
    CreateDirectoryA(path, NULL);
#else
    mkdir(path, 0777);
#endif
}

/* 1 when the directory was created by this call, 0 when it
 * already existed, -1 on error. Code allocation relies on the
 * distinction: an existing task directory is a collision, never
 * a reuse. */
static int make_dir_fresh(const char *path) {
#ifdef _WIN32
    if (CreateDirectoryA(path, NULL)) return 1;
    return GetLastError() == ERROR_ALREADY_EXISTS ? 0 : -1;
#else
    if (mkdir(path, 0777) == 0) return 1;
    return errno == EEXIST ? 0 : -1;
#endif
}

static int file_exists(const char *path) {
    FILE *f = fopen(path, "r");
    if (f) { fclose(f); return 1; }
    return 0;
}

/* ---------------- pure helpers ---------------- */

int tether_tasks_parse_code(const char *text, long *num) {
    if (!text || text[0] != 'T' || text[1] != '-') return 0;
    const char *p = text + 2;
    if (!*p) return 0;
    long v = 0;
    int digits = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        if (++digits > 9) return 0;
        v = v * 10 + (*p - '0');
    }
    if (v < 1) return 0;
    if (num) *num = v;
    return 1;
}

void tether_tasks_format_code(long num, char *out, size_t out_len) {
    if (num < 10000)
        snprintf(out, out_len, "T-%04ld", num);
    else
        snprintf(out, out_len, "T-%ld", num);
}

int tether_tasks_transition(const char *state, int action,
                            char *next_out, size_t out_len) {
    const char *next = NULL;
    int closed = state && strcmp(state, "closed") == 0;
    switch (action) {
    case TETHER_TASK_ACT_FOLLOWUP:
        if (!closed) next = state;
        break;
    case TETHER_TASK_ACT_ANSWER:
        if (!closed) next = "answered";
        break;
    case TETHER_TASK_ACT_CLOSE:
        if (!closed) next = "closed";
        break;
    case TETHER_TASK_ACT_DISPATCH_BEGIN:
        if (state && strcmp(state, "open") == 0) next = "working";
        break;
    case TETHER_TASK_ACT_DISPATCH_FAIL:
        if (state && strcmp(state, "working") == 0) next = "open";
        break;
    default:
        break;
    }
    if (!next) return 0;
    if (next_out && out_len) snprintf(next_out, out_len, "%s", next);
    return 1;
}

int tether_tasks_sanitize_name(const char *name, char *out,
                               size_t out_len) {
    if (!name || !out || out_len < 2) return 0;
    /* Basename only: a name is a file name, never a path. */
    const char *base = name;
    for (const char *p = name; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    size_t w = 0;
    for (const char *p = base; *p && w + 1 < out_len; p++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                 c == '-';
        out[w++] = ok ? c : '_';
    }
    out[w] = '\0';
    /* Leading dots strip (no hidden files, no "." or ".."). */
    size_t lead = 0;
    while (out[lead] == '.') lead++;
    if (lead) {
        memmove(out, out + lead, strlen(out + lead) + 1);
    }
    return out[0] != '\0';
}

/* Canonical form of a caller-supplied code ("T-1" and
 * "T-0001" name the same task; the directory on disk carries
 * the formatted form). Every public store entry canonicalizes
 * first, so a code can never split into two directories. */
static int canon_code(const char *code, char *out, size_t out_len) {
    long num = 0;
    if (!tether_tasks_parse_code(code, &num)) return 0;
    tether_tasks_format_code(num, out, out_len);
    return 1;
}

/* ---------------- event log: append ---------------- */

/* Append one pre-built JSON line to a task's log, append-and-
 * flush per event (the bridge journal's discipline). */
static int append_line(const char *data_dir, const char *code,
                       const char *line) {
    char path[TETHER_PATH_MAX];
    task_log_path(data_dir, code, path, sizeof path);
    FILE *f = fopen(path, "a");
    if (!f) return 0;
    fputs(line, f);
    fputc('\n', f);
    fclose(f);
    return 1;
}

static void event_ts(StrBuf *sb) {
    char now[32];
    tether_now_utc(now, sizeof now);
    sb_puts(sb, "{\"ts\":");
    sb_put_json_string(sb, now);
}

static int append_message_event(const char *data_dir,
                                const char *code, const char *role,
                                const char *label, const char *text) {
    StrBuf sb;
    sb_init(&sb);
    event_ts(&sb);
    sb_puts(&sb, ",\"event\":\"message\",\"role\":");
    sb_put_json_string(&sb, role);
    sb_puts(&sb, ",\"label\":");
    sb_put_json_string(&sb, label ? label : "");
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text ? text : "");
    sb_putc(&sb, '}');
    int ok = sb.buf && append_line(data_dir, code, sb.buf);
    sb_free(&sb);
    return ok;
}

static int append_state_event(const char *data_dir, const char *code,
                              const char *state, const char *note) {
    StrBuf sb;
    sb_init(&sb);
    event_ts(&sb);
    sb_puts(&sb, ",\"event\":\"state\",\"state\":");
    sb_put_json_string(&sb, state);
    sb_puts(&sb, ",\"note\":");
    sb_put_json_string(&sb, note ? note : "");
    sb_putc(&sb, '}');
    int ok = sb.buf && append_line(data_dir, code, sb.buf);
    sb_free(&sb);
    return ok;
}

int tether_tasks_append_note(const char *data_dir, const char *code,
                             const char *text) {
    char canon[TETHER_TASK_CODE_MAX];
    if (!canon_code(code, canon, sizeof canon))
        return TETHER_TASK_NOT_FOUND;
    StrBuf sb;
    sb_init(&sb);
    event_ts(&sb);
    sb_puts(&sb, ",\"event\":\"note\",\"text\":");
    sb_put_json_string(&sb, text ? text : "");
    sb_putc(&sb, '}');
    int ok = sb.buf && append_line(data_dir, canon, sb.buf);
    sb_free(&sb);
    return ok ? TETHER_TASK_OK : TETHER_TASK_IO;
}

/* ---------------- event log: fold ---------------- */

/* Read a whole file (bounded). Malloc'd, NULL on failure. */
static char *read_all(const char *path, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(cap + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, cap, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

int tether_tasks_load(const char *data_dir, const char *code,
                      TetherTaskInfo *info, StrBuf *thread_out) {
    if (!data_dir || !code || !info) return TETHER_TASK_BAD_ARG;
    char canon[TETHER_TASK_CODE_MAX];
    if (!canon_code(code, canon, sizeof canon))
        return TETHER_TASK_NOT_FOUND;
    code = canon;
    char path[TETHER_PATH_MAX];
    task_log_path(data_dir, code, path, sizeof path);
    if (!file_exists(path)) return TETHER_TASK_NOT_FOUND;
    char *text = read_all(path, TASK_FOLD_CAP);
    if (!text) return TETHER_TASK_IO;

    memset(info, 0, sizeof *info);
    snprintf(info->code, sizeof info->code, "%s", code);
    snprintf(info->state, sizeof info->state, "open");

    char *cursor = text;
    while (cursor && *cursor) {
        char *nl = strchr(cursor, '\n');
        size_t linelen = nl ? (size_t)(nl - cursor) : strlen(cursor);
        char *line = (char *)malloc(linelen + 1);
        if (!line) break;
        memcpy(line, cursor, linelen);
        line[linelen] = '\0';
        cursor = nl ? nl + 1 : NULL;

        char err[64];
        Json *j = json_parse(line, err, sizeof err);
        free(line);
        if (!j) continue; /* a torn final line never folds */
        const char *ts = json_get_string(j, "ts", "");
        const char *event = json_get_string(j, "event", "");
        if (ts[0]) snprintf(info->updated, sizeof info->updated, "%s", ts);
        if (strcmp(event, "created") == 0) {
            const char *st = json_get_string(j, "state", "open");
            snprintf(info->state, sizeof info->state, "%s", st);
            snprintf(info->driver, sizeof info->driver, "%s",
                     json_get_string(j, "driver", ""));
            snprintf(info->created, sizeof info->created, "%s", ts);
            const char *brief = json_get_string(j, "brief", "");
            tether_oneline(info->brief, sizeof info->brief, brief,
                           sizeof info->brief - 1);
            if (thread_out) {
                sb_printf(thread_out, "%s [brief] %s\n", ts, brief);
            }
        } else if (strcmp(event, "message") == 0) {
            const char *role = json_get_string(j, "role", "");
            const char *label = json_get_string(j, "label", "");
            const char *txt = json_get_string(j, "text", "");
            info->messages++;
            if (strcmp(role, "answer") == 0 &&
                strcmp(info->state, "closed") != 0)
                snprintf(info->state, sizeof info->state, "answered");
            if (thread_out) {
                if (label[0])
                    sb_printf(thread_out, "%s [%s %s] %s\n", ts, role,
                              label, txt);
                else
                    sb_printf(thread_out, "%s [%s] %s\n", ts, role, txt);
            }
        } else if (strcmp(event, "state") == 0) {
            const char *st = json_get_string(j, "state", "");
            if (st[0]) snprintf(info->state, sizeof info->state, "%s", st);
            if (thread_out) {
                const char *note = json_get_string(j, "note", "");
                if (note[0])
                    sb_printf(thread_out, "%s [state] %s (%s)\n", ts,
                              st, note);
                else
                    sb_printf(thread_out, "%s [state] %s\n", ts, st);
            }
        } else if (strcmp(event, "attachment") == 0) {
            info->attachments++;
            if (thread_out) {
                sb_printf(thread_out, "%s [attachment] %s (%lld bytes)\n",
                          ts, json_get_string(j, "name", ""),
                          (long long)json_get_number(j, "bytes", 0));
            }
        } else if (strcmp(event, "note") == 0) {
            if (thread_out) {
                sb_printf(thread_out, "%s [note] %s\n", ts,
                          json_get_string(j, "text", ""));
            }
        }
        json_free(j);
    }
    free(text);
    return TETHER_TASK_OK;
}

/* Current state of a task, folded fresh. */
static int load_state(const char *data_dir, const char *code,
                      char *state_out, size_t out_len) {
    TetherTaskInfo info;
    int rc = tether_tasks_load(data_dir, code, &info, NULL);
    if (rc != TETHER_TASK_OK) return rc;
    snprintf(state_out, out_len, "%s", info.state);
    return TETHER_TASK_OK;
}

/* ---------------- the store ---------------- */

/* Every code on disk, as numbers, ascending. Returns the count
 * found (possibly more than max; only the first max are kept,
 * and the largest is always among them when count <= max). */
static int disk_codes(const char *data_dir, long *nums, int max) {
    char root[TETHER_PATH_MAX];
    tasks_root(data_dir, root, sizeof root);
    int count = 0;
#ifdef _WIN32
    char pat[TETHER_PATH_MAX];
    snprintf(pat, sizeof pat, "%s\\*", root);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        long v = 0;
        if (!tether_tasks_parse_code(fd.cFileName, &v)) continue;
        if (count < max) nums[count] = v;
        count++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(root);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        long v = 0;
        if (!tether_tasks_parse_code(e->d_name, &v)) continue;
        if (count < max) nums[count] = v;
        count++;
    }
    closedir(d);
#endif
    /* Insertion sort: task counts are small and this keeps the
     * scan honest without a comparator callback. */
    int kept = count < max ? count : max;
    for (int i = 1; i < kept; i++) {
        long v = nums[i];
        int k = i - 1;
        while (k >= 0 && nums[k] > v) { nums[k + 1] = nums[k]; k--; }
        nums[k + 1] = v;
    }
    return count;
}

static long counter_file_value(const char *data_dir) {
    char path[TETHER_PATH_MAX];
    join2(path, sizeof path, data_dir, "task-counter.txt");
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char buf[32];
    long v = 0;
    if (fgets(buf, sizeof buf, f)) v = strtol(buf, NULL, 10);
    fclose(f);
    return v < 0 ? 0 : v;
}

static void counter_file_write(const char *data_dir, long value) {
    char path[TETHER_PATH_MAX];
    join2(path, sizeof path, data_dir, "task-counter.txt");
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%ld\n", value);
    fclose(f);
}

int tether_tasks_create(const char *data_dir, const char *brief,
                        const char *driver_label,
                        const char *origin,
                        char *code_out, size_t code_len) {
    if (!data_dir || !brief) return TETHER_TASK_BAD_ARG;
    char root[TETHER_PATH_MAX];
    tasks_root(data_dir, root, sizeof root);
    make_dir(data_dir);
    make_dir(root);

    long nums[256];
    int n = disk_codes(data_dir, nums, 256);
    long next = counter_file_value(data_dir);
    if (n > 0) {
        long hi = nums[(n < 256 ? n : 256) - 1];
        if (hi > next) next = hi;
    }
    next++;

    for (int attempt = 0; attempt < 64; attempt++, next++) {
        char code[TETHER_TASK_CODE_MAX];
        tether_tasks_format_code(next, code, sizeof code);
        char dir[TETHER_PATH_MAX];
        task_dir(data_dir, code, dir, sizeof dir);
        int made = make_dir_fresh(dir);
        if (made == 0) continue; /* collision: never reuse */
        if (made < 0) return TETHER_TASK_IO;
        char adir[TETHER_PATH_MAX];
        task_attach_dir(data_dir, code, adir, sizeof adir);
        make_dir(adir);
        counter_file_write(data_dir, next);

        StrBuf sb;
        sb_init(&sb);
        event_ts(&sb);
        sb_puts(&sb, ",\"event\":\"created\",\"state\":\"open\",\"driver\":");
        sb_put_json_string(&sb, driver_label ? driver_label : "");
        sb_puts(&sb, ",\"origin\":");
        sb_put_json_string(&sb, origin ? origin : "");
        sb_puts(&sb, ",\"brief\":");
        sb_put_json_string(&sb, brief);
        sb_putc(&sb, '}');
        int ok = sb.buf && append_line(data_dir, code, sb.buf);
        sb_free(&sb);
        if (!ok) return TETHER_TASK_IO;
        if (code_out && code_len)
            snprintf(code_out, code_len, "%s", code);
        return TETHER_TASK_OK;
    }
    return TETHER_TASK_IO;
}

int tether_tasks_append_message(const char *data_dir,
                                const char *code,
                                const char *role, const char *label,
                                const char *text) {
    if (!role ||
        (strcmp(role, "followup") != 0 && strcmp(role, "answer") != 0))
        return TETHER_TASK_BAD_ARG;
    char canon[TETHER_TASK_CODE_MAX];
    if (!canon_code(code, canon, sizeof canon))
        return TETHER_TASK_NOT_FOUND;
    char state[16];
    int rc = load_state(data_dir, canon, state, sizeof state);
    if (rc != TETHER_TASK_OK) return rc;
    int action = strcmp(role, "answer") == 0 ? TETHER_TASK_ACT_ANSWER
                                             : TETHER_TASK_ACT_FOLLOWUP;
    if (!tether_tasks_transition(state, action, NULL, 0))
        return TETHER_TASK_CLOSED;
    return append_message_event(data_dir, canon, role, label, text)
               ? TETHER_TASK_OK
               : TETHER_TASK_IO;
}

int tether_tasks_append_dispatch_state(const char *data_dir,
                                       const char *code, int action,
                                       const char *note) {
    if (action != TETHER_TASK_ACT_DISPATCH_BEGIN &&
        action != TETHER_TASK_ACT_DISPATCH_FAIL)
        return TETHER_TASK_BAD_ARG;
    char canon[TETHER_TASK_CODE_MAX];
    if (!canon_code(code, canon, sizeof canon))
        return TETHER_TASK_NOT_FOUND;
    char state[16];
    int rc = load_state(data_dir, canon, state, sizeof state);
    if (rc != TETHER_TASK_OK) return rc;
    char next[16];
    if (!tether_tasks_transition(state, action, next, sizeof next))
        return TETHER_TASK_CLOSED;
    return append_state_event(data_dir, canon, next, note)
               ? TETHER_TASK_OK
               : TETHER_TASK_IO;
}

int tether_tasks_close(const char *data_dir, const char *code) {
    char canon[TETHER_TASK_CODE_MAX];
    if (!canon_code(code, canon, sizeof canon))
        return TETHER_TASK_NOT_FOUND;
    char state[16];
    int rc = load_state(data_dir, canon, state, sizeof state);
    if (rc != TETHER_TASK_OK) return rc;
    char next[16];
    if (!tether_tasks_transition(state, TETHER_TASK_ACT_CLOSE, next,
                                 sizeof next))
        return TETHER_TASK_CLOSED;
    return append_state_event(data_dir, canon, next, "")
               ? TETHER_TASK_OK
               : TETHER_TASK_IO;
}

int tether_tasks_attach(const char *data_dir, const char *code,
                        const char *name, const char *text) {
    if (!name || !text) return TETHER_TASK_BAD_ARG;
    size_t bytes = strlen(text);
    if (bytes > TETHER_TASK_ATTACH_MAX) return TETHER_TASK_BAD_ARG;
    char safe[256];
    if (!tether_tasks_sanitize_name(name, safe, sizeof safe))
        return TETHER_TASK_BAD_ARG;
    char canon[TETHER_TASK_CODE_MAX];
    if (!canon_code(code, canon, sizeof canon))
        return TETHER_TASK_NOT_FOUND;
    char state[16];
    int rc = load_state(data_dir, canon, state, sizeof state);
    if (rc != TETHER_TASK_OK) return rc;
    if (strcmp(state, "closed") == 0) return TETHER_TASK_CLOSED;

    char adir[TETHER_PATH_MAX];
    task_attach_dir(data_dir, canon, adir, sizeof adir);
    make_dir(adir);
    char path[TETHER_PATH_MAX];
    join2(path, sizeof path, adir, safe);
    FILE *f = fopen(path, "wb");
    if (!f) return TETHER_TASK_IO;
    if (bytes && fwrite(text, 1, bytes, f) != bytes) {
        fclose(f);
        return TETHER_TASK_IO;
    }
    fclose(f);

    StrBuf sb;
    sb_init(&sb);
    event_ts(&sb);
    sb_puts(&sb, ",\"event\":\"attachment\",\"name\":");
    sb_put_json_string(&sb, safe);
    sb_printf(&sb, ",\"bytes\":%zu}", bytes);
    int ok = sb.buf && append_line(data_dir, canon, sb.buf);
    sb_free(&sb);
    return ok ? TETHER_TASK_OK : TETHER_TASK_IO;
}

int tether_tasks_list_attachments(const char *data_dir,
                                  const char *code, StrBuf *out) {
    char canon[TETHER_TASK_CODE_MAX];
    if (!canon_code(code, canon, sizeof canon)) return 0;
    char adir[TETHER_PATH_MAX];
    task_attach_dir(data_dir, canon, adir, sizeof adir);
    /* Collect names first so the listing is sorted (directory
     * order is the filesystem's, not an order worth showing). */
    char names[128][256];
    int count = 0;
#ifdef _WIN32
    char pat[TETHER_PATH_MAX];
    snprintf(pat, sizeof pat, "%s\\*", adir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (count < 128)
            snprintf(names[count++], 256, "%s", fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(adir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && count < 128) {
        if (e->d_name[0] == '.') continue;
        snprintf(names[count++], 256, "%s", e->d_name);
    }
    closedir(d);
#endif
    for (int i = 1; i < count; i++) {
        char tmp[256];
        snprintf(tmp, sizeof tmp, "%s", names[i]);
        int k = i - 1;
        while (k >= 0 && strcmp(names[k], tmp) > 0) {
            snprintf(names[k + 1], 256, "%s", names[k]);
            k--;
        }
        snprintf(names[k + 1], 256, "%s", tmp);
    }
    for (int i = 0; i < count; i++) {
        char path[TETHER_PATH_MAX];
        join2(path, sizeof path, adir, names[i]);
        long size = 0;
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            size = ftell(f);
            fclose(f);
        }
        if (out) sb_printf(out, "%s (%ld bytes)\n", names[i], size);
    }
    return count;
}

int tether_tasks_scan(const char *data_dir, TetherTaskInfo *infos,
                      int max) {
    if (!data_dir || !infos || max <= 0) return 0;
    long nums[256];
    int n = disk_codes(data_dir, nums, 256);
    int kept = n < max ? n : max;
    if (kept > 256) kept = 256;
    int stored = 0;
    for (int i = 0; i < kept; i++) {
        char code[TETHER_TASK_CODE_MAX];
        tether_tasks_format_code(nums[i], code, sizeof code);
        if (tether_tasks_load(data_dir, code, &infos[stored], NULL) ==
            TETHER_TASK_OK)
            stored++;
    }
    return stored;
}

/* ---------------- drivers ---------------- */

const TetherTaskDriver *tether_tasks_find_driver(
    const TetherConfig *cfg, const char *label) {
    if (!cfg || !label) return NULL;
    for (int i = 0; i < cfg->task_driver_count; i++)
        if (strcmp(cfg->task_drivers[i].name, label) == 0)
            return &cfg->task_drivers[i];
    return NULL;
}

static long long g_dispatch_timeout_ms = 0;

void tether_tasks_set_dispatch_timeout_ms(long long ms) {
    g_dispatch_timeout_ms = ms;
}

static int dispatch_timeout_ms(void) {
    if (g_dispatch_timeout_ms > 0)
        return (int)g_dispatch_timeout_ms;
    return TASK_DISPATCH_DEFAULT_MS;
}

#ifdef _WIN32

int tether_tasks_run_driver(const char *command, const char *input,
                            int timeout_ms, StrBuf *out,
                            int *exit_code, int *truncated) {
    if (truncated) *truncated = 0;
    if (exit_code) *exit_code = -1;
    if (!command || timeout_ms <= 0) return -1;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;
    HANDLE out_rd = NULL, out_wr = NULL, in_rd = NULL, in_wr = NULL;
    if (!CreatePipe(&out_rd, &out_wr, &sa, 0)) return -1;
    if (!CreatePipe(&in_rd, &in_wr, &sa, 0)) {
        CloseHandle(out_rd);
        CloseHandle(out_wr);
        return -1;
    }
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);

    char full[8192];
    snprintf(full, sizeof full, "cmd.exe /C %s", command);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = out_wr;
    si.hStdError = out_wr;
    si.hStdInput = in_rd;
    if (!CreateProcessA(NULL, full, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(out_rd);
        CloseHandle(out_wr);
        CloseHandle(in_rd);
        CloseHandle(in_wr);
        return -1;
    }
    CloseHandle(out_wr);
    CloseHandle(in_rd);

    /* Feed the brief, then close stdin so the driver sees the
     * end of its turn (agent.h oneshot semantics). */
    const char *ip = input ? input : "";
    size_t ilen = strlen(ip), isent = 0;
    DWORD waited = 0;
    int timed_out = 0, exited = 0;
    size_t stored = 0;
    for (;;) {
        if (isent < ilen) {
            DWORD chunk = (DWORD)(ilen - isent);
            if (chunk > 4096) chunk = 4096;
            DWORD wrote = 0;
            if (WriteFile(in_wr, ip + isent, chunk, &wrote, NULL))
                isent += wrote;
            else
                isent = ilen; /* reader gone: stop feeding */
            if (isent >= ilen) {
                CloseHandle(in_wr);
                in_wr = NULL;
            }
        }
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(out_rd, NULL, 0, NULL, &avail, NULL))
                break;
            if (avail == 0) break;
            char buf[4096];
            DWORD want = avail < sizeof buf ? avail : (DWORD)sizeof buf;
            DWORD got = 0;
            if (!ReadFile(out_rd, buf, want, &got, NULL) || got == 0)
                break;
            if (out) {
                size_t room = stored < TETHER_TASK_ANSWER_CAP
                                  ? TETHER_TASK_ANSWER_CAP - stored
                                  : 0;
                size_t take = got < room ? got : room;
                if (take) sb_putn(out, buf, take);
                stored += take;
                if (take < got && truncated) *truncated = 1;
            }
        }
        if (exited) break;
        DWORD w = WaitForSingleObject(pi.hProcess, 50);
        if (w == WAIT_OBJECT_0) {
            exited = 1; /* loop back and drain before returning */
            continue;
        }
        waited += 50;
        if ((int)waited >= timeout_ms) {
            timed_out = 1;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            exited = 1;
        }
    }
    if (in_wr) CloseHandle(in_wr);
    CloseHandle(out_rd);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (timed_out) return -2;
    if (exit_code) *exit_code = (int)code;
    return 0;
}

#else /* POSIX */

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int tether_tasks_run_driver(const char *command, const char *input,
                            int timeout_ms, StrBuf *out,
                            int *exit_code, int *truncated) {
    if (truncated) *truncated = 0;
    if (exit_code) *exit_code = -1;
    if (!command || timeout_ms <= 0) return -1;

    int inpipe[2], outpipe[2];
    if (pipe(inpipe) != 0) return -1;
    if (pipe(outpipe) != 0) {
        close(inpipe[0]);
        close(inpipe[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(inpipe[0]); close(inpipe[1]);
        close(outpipe[0]); close(outpipe[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(inpipe[0], STDIN_FILENO);
        dup2(outpipe[1], STDOUT_FILENO);
        dup2(outpipe[1], STDERR_FILENO);
        close(inpipe[0]); close(inpipe[1]);
        close(outpipe[0]); close(outpipe[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    close(inpipe[0]);
    close(outpipe[1]);
    /* A driver that never reads stdin must not take the server
     * down with SIGPIPE when it exits early. */
    void (*old_pipe)(int) = signal(SIGPIPE, SIG_IGN);

    int in_fd = inpipe[1], out_fd = outpipe[0];
    fcntl(in_fd, F_SETFL, O_NONBLOCK);
    fcntl(out_fd, F_SETFL, O_NONBLOCK);
    const char *ip = input ? input : "";
    size_t ilen = strlen(ip), isent = 0;
    int in_open = 1, out_open = 1, reaped = 0, status = 0;
    size_t stored = 0;
    long long deadline = now_ms() + timeout_ms;
    int timed_out = 0;

    while (out_open || (in_open && !reaped) || !reaped) {
        if (!reaped && waitpid(pid, &status, WNOHANG) == pid)
            reaped = 1;
        long long remain = deadline - now_ms();
        if (remain <= 0 && !reaped) {
            timed_out = 1;
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            reaped = 1;
            break;
        }
        struct pollfd pf[2];
        int nf = 0, ii = -1, oi = -1;
        if (in_open) {
            ii = nf;
            pf[nf].fd = in_fd;
            pf[nf].events = POLLOUT;
            pf[nf].revents = 0;
            nf++;
        }
        if (out_open) {
            oi = nf;
            pf[nf].fd = out_fd;
            pf[nf].events = POLLIN;
            pf[nf].revents = 0;
            nf++;
        }
        if (nf == 0) {
            if (reaped) break;
            struct timespec ts = { 0, 10 * 1000 * 1000 };
            nanosleep(&ts, NULL);
            continue;
        }
        int slice = remain > 50 ? 50 : (int)(remain > 0 ? remain : 0);
        if (poll(pf, (nfds_t)nf, slice) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ii >= 0 && (pf[ii].revents & (POLLOUT | POLLERR | POLLHUP))) {
            if (pf[ii].revents & POLLOUT) {
                ssize_t w = write(in_fd, ip + isent, ilen - isent);
                if (w > 0) isent += (size_t)w;
                if (w < 0 && errno != EAGAIN && errno != EINTR)
                    isent = ilen;
            } else {
                isent = ilen;
            }
            if (isent >= ilen) {
                close(in_fd);
                in_open = 0;
            }
        }
        if (oi >= 0 && (pf[oi].revents & (POLLIN | POLLERR | POLLHUP))) {
            char buf[4096];
            ssize_t r = read(out_fd, buf, sizeof buf);
            if (r > 0) {
                if (out) {
                    size_t room = stored < TETHER_TASK_ANSWER_CAP
                                      ? TETHER_TASK_ANSWER_CAP - stored
                                      : 0;
                    size_t take = (size_t)r < room ? (size_t)r : room;
                    if (take) sb_putn(out, buf, take);
                    stored += take;
                    if (take < (size_t)r && truncated) *truncated = 1;
                }
            } else if (r == 0) {
                close(out_fd);
                out_open = 0;
            } else if (errno != EAGAIN && errno != EINTR) {
                close(out_fd);
                out_open = 0;
            }
        }
        if (reaped && !out_open) break;
    }
    if (in_open) close(in_fd);
    if (out_open) close(out_fd);
    if (!reaped) waitpid(pid, &status, 0);
    signal(SIGPIPE, old_pipe);
    if (timed_out) return -2;
    if (exit_code) {
        if (WIFEXITED(status)) *exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) *exit_code = 128 + WTERMSIG(status);
    }
    return 0;
}

#endif /* _WIN32 */

/* ---------------- the tools ---------------- */

const char TETHER_TASKS_TOOLS_JSON[] =
    "["
    "{\"name\":\"task_create\","
    "\"description\":\"Create a task from a plain-words brief and return its short code (T-0001, T-0002, ...; codes are never reused). The brief is saved with the task under the data directory, with any follow-ups, the answer, and files attached along the way. With a 'driver' label naming a task_driver.<label> command in tether.conf, the brief is also dispatched to that driver (oneshot: the brief on its stdin, its stdout recorded as the task's answer); without one, or with a label no driver is configured under, the task is a tracked work item and nothing is simulated. Governed by the permission model (gate subject 'task_create', or 'task_dispatch <label>' when a driver label is given).\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"brief\":{\"type\":\"string\",\"description\":\"The work, in plain words.\"},"
    "\"driver\":{\"type\":\"string\",\"description\":\"Optional task_driver label from tether.conf to dispatch the brief to.\"},"
    "\"attachment_name\":{\"type\":\"string\",\"description\":\"Optional file name to save attachment_text under, with the task.\"},"
    "\"attachment_text\":{\"type\":\"string\",\"description\":\"Optional text content for the attachment (max 512 KiB).\"}"
    "},\"required\":[\"brief\"]}},"
    "{\"name\":\"task_list\","
    "\"description\":\"List the tasks: code, state (open, working, answered, closed), driver label, last-updated time, and the brief's first line. An optional 'state' argument filters to one state. Read-only.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"state\":{\"type\":\"string\",\"description\":\"Optional state filter: open, working, answered, or closed.\"}"
    "}}},"
    "{\"name\":\"task_get\","
    "\"description\":\"Read one task in full: its state, driver, timestamps, attachment list, and the whole thread (brief, follow-ups, answers, notes) in order. Read-only.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"code\":{\"type\":\"string\",\"description\":\"The task code, e.g. 'T-0001'.\"}"
    "},\"required\":[\"code\"]}},"
    "{\"name\":\"task_reply\","
    "\"description\":\"Append a message to a task's thread under its code: a follow-up by default, or the task's answer with kind 'answer' (an answer moves the task to answered). A closed task accepts no further messages. An optional attachment (attachment_name + attachment_text) is saved with the task in the same call. Governed by the permission model (gate subject 'task_reply <code>').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"code\":{\"type\":\"string\",\"description\":\"The task code, e.g. 'T-0001'.\"},"
    "\"text\":{\"type\":\"string\",\"description\":\"The message text.\"},"
    "\"kind\":{\"type\":\"string\",\"description\":\"'followup' (default) or 'answer'.\"},"
    "\"attachment_name\":{\"type\":\"string\",\"description\":\"Optional file name to save attachment_text under, with the task.\"},"
    "\"attachment_text\":{\"type\":\"string\",\"description\":\"Optional text content for the attachment (max 512 KiB).\"}"
    "},\"required\":[\"code\",\"text\"]}},"
    "{\"name\":\"task_close\","
    "\"description\":\"Close a task under its code. The task, its thread, and its files stay on disk and readable; a closed task accepts no further messages and its code is never reused. Governed by the permission model (gate subject 'task_close <code>').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"code\":{\"type\":\"string\",\"description\":\"The task code, e.g. 'T-0001'.\"}"
    "},\"required\":[\"code\"]}}"
    "]";

int tether_tasks_register(void) { return 5; }

/* Run the generalized gate for a subject. On refusal the
 * standard permission text is in out and 0 is returned
 * (telemetry.c's shape). */
static int gate_or_explain(TetherConfig *cfg, const char *origin,
                           const char *subject, StrBuf *out) {
    if (tether_permission_check_from(cfg, origin, subject)) return 1;
    sb_printf(out,
              "Permission not granted. Muse Tether is in ask-first mode and no "
              "grant pattern in grants.txt matches this call's subject. The "
              "request has been recorded in permission-requests.log in the "
              "Muse Tether data directory. The machine's owner can allow it "
              "once from the app, or allow it forever by adding a matching "
              "pattern to grants.txt.\n"
              "Subject: %s", subject);
    return 0;
}

static const char *store_err_text(int rc) {
    switch (rc) {
    case TETHER_TASK_NOT_FOUND: return "no task with that code";
    case TETHER_TASK_CLOSED: return "the task is closed";
    case TETHER_TASK_IO: return "the task store could not be written";
    default: return "bad argument";
    }
}

/* Validate the optional attachment argument pair before any
 * state is created or changed, so a bad attachment never
 * leaves a half-done call behind. Returns 1 when the pair is
 * absent or valid; on 0, out holds the refusal. */
static int attachment_args_ok(const Json *args, StrBuf *out,
                              const char **name_out,
                              const char **text_out) {
    const char *name = json_get_string(args, "attachment_name", NULL);
    const char *text = json_get_string(args, "attachment_text", NULL);
    *name_out = name;
    *text_out = text;
    if (!name && !text) return 1;
    if (!name || !text) {
        sb_puts(out, "attachment_name and attachment_text must be "
                     "given together.");
        return 0;
    }
    if (strlen(text) > TETHER_TASK_ATTACH_MAX) {
        sb_printf(out, "attachment_text is %zu bytes; the limit is "
                       "%d bytes.", strlen(text),
                  TETHER_TASK_ATTACH_MAX);
        return 0;
    }
    char safe[256];
    if (!tether_tasks_sanitize_name(name, safe, sizeof safe)) {
        sb_puts(out, "attachment_name has no usable file name in it.");
        return 0;
    }
    return 1;
}

static int tool_task_create(TetherConfig *cfg, const char *origin,
                            const Json *args, StrBuf *out,
                            char *summary, size_t summary_len) {
    const char *brief = json_get_string(args, "brief", NULL);
    if (!brief || !*brief) {
        sb_puts(out, "task_create: missing required argument 'brief'.");
        return 1;
    }
    const char *driver = json_get_string(args, "driver", NULL);
    if (driver && !*driver) driver = NULL;

    char subject[256];
    if (driver)
        snprintf(subject, sizeof subject, "task_dispatch %s", driver);
    else
        snprintf(subject, sizeof subject, "task_create");
    if (summary && summary_len)
        tether_oneline(summary, summary_len, subject, 160);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    const char *att_name = NULL, *att_text = NULL;
    if (!attachment_args_ok(args, out, &att_name, &att_text)) return 1;

    char code[TETHER_TASK_CODE_MAX];
    int rc = tether_tasks_create(cfg->data_dir, brief, driver,
                                 origin ? origin : "", code,
                                 sizeof code);
    if (rc != TETHER_TASK_OK) {
        sb_printf(out, "task_create: %s.", store_err_text(rc));
        return 1;
    }
    if (att_name) {
        rc = tether_tasks_attach(cfg->data_dir, code, att_name,
                                 att_text);
        if (rc != TETHER_TASK_OK) {
            sb_printf(out, "task %s was created, but the attachment "
                           "was not saved: %s.", code,
                      store_err_text(rc));
            return 1;
        }
    }
    if (!driver) {
        sb_printf(out, "task: %s\nstate: open\n"
                       "The brief is saved with the task. Follow up "
                       "or answer it with task_reply, read it with "
                       "task_get.", code);
        return 0;
    }
    const TetherTaskDriver *drv = tether_tasks_find_driver(cfg, driver);
    if (!drv) {
        sb_printf(out, "task: %s\nstate: open\ndriver: %s\n"
                       "No driver is configured under the label '%s' "
                       "in tether.conf, so nothing was dispatched. "
                       "The task is a tracked work item; answer it "
                       "with task_reply.", code, driver, driver);
        return 0;
    }
    if (tether_kill_switch_engaged(cfg)) {
        char note[256];
        snprintf(note, sizeof note,
                 "dispatch to driver '%s' skipped: the kill switch "
                 "(tether.stop) is engaged", driver);
        tether_tasks_append_note(cfg->data_dir, code, note);
        sb_printf(out, "task: %s\nstate: open\ndriver: %s\n"
                       "The kill switch (tether.stop) is engaged, so "
                       "the brief was not dispatched. The task is a "
                       "tracked work item until the switch is lifted.",
                  code, driver);
        return 0;
    }
    char begin_note[256];
    snprintf(begin_note, sizeof begin_note, "dispatched to driver '%s'",
             driver);
    tether_tasks_append_dispatch_state(cfg->data_dir, code,
                                       TETHER_TASK_ACT_DISPATCH_BEGIN,
                                       begin_note);

    StrBuf answer;
    sb_init(&answer);
    int exit_code = -1, truncated = 0;
    int drc = tether_tasks_run_driver(drv->command, brief,
                                      dispatch_timeout_ms(), &answer,
                                      &exit_code, &truncated);
    if (drc == 0 && exit_code == 0) {
        if (truncated)
            tether_tasks_append_note(
                cfg->data_dir, code,
                "the driver's answer was truncated at 256 KiB");
        tether_tasks_append_message(cfg->data_dir, code, "answer",
                                    driver,
                                    answer.buf ? answer.buf : "");
        sb_printf(out, "task: %s\nstate: answered\ndriver: %s\n"
                       "The driver answered; its reply (%zu bytes) "
                       "is saved with the task. Read it with "
                       "task_get.", code, driver, answer.len);
        sb_free(&answer);
        return 0;
    }
    /* Every failure lands honestly: a note on the task, the
     * state back to open, and an error result that names the
     * code so the caller can follow up. */
    char note[320];
    if (drc == -1) {
        snprintf(note, sizeof note,
                 "driver '%s' could not be started; no answer was "
                 "recorded", driver);
    } else if (drc == -2) {
        snprintf(note, sizeof note,
                 "driver '%s' did not finish within %d ms and was "
                 "stopped; no answer was recorded", driver,
                 dispatch_timeout_ms());
    } else {
        snprintf(note, sizeof note,
                 "driver '%s' exited with code %d; its output was "
                 "not recorded as an answer", driver, exit_code);
    }
    tether_tasks_append_note(cfg->data_dir, code, note);
    tether_tasks_append_dispatch_state(cfg->data_dir, code,
                                       TETHER_TASK_ACT_DISPATCH_FAIL,
                                       "dispatch failed");
    sb_printf(out, "task: %s\nstate: open\ndriver: %s\n%s. "
                   "The task stays open; follow up with task_reply "
                   "or task_get.", code, driver, note);
    sb_free(&answer);
    return 1;
}

static int tool_task_list(TetherConfig *cfg, const Json *args,
                          StrBuf *out, char *summary,
                          size_t summary_len) {
    const char *filter = json_get_string(args, "state", NULL);
    if (filter && !*filter) filter = NULL;
    if (filter && strcmp(filter, "open") != 0 &&
        strcmp(filter, "working") != 0 &&
        strcmp(filter, "answered") != 0 &&
        strcmp(filter, "closed") != 0) {
        sb_printf(out, "task_list: unknown state '%s' (open, working, "
                       "answered, closed).", filter);
        return 1;
    }
    if (summary && summary_len)
        snprintf(summary, summary_len, "task_list%s%s",
                 filter ? " " : "", filter ? filter : "");
    TetherTaskInfo infos[256];
    int n = tether_tasks_scan(cfg->data_dir, infos, 256);
    int shown = 0;
    StrBuf body;
    sb_init(&body);
    for (int i = 0; i < n; i++) {
        if (filter && strcmp(infos[i].state, filter) != 0) continue;
        shown++;
        sb_printf(&body, "%s [%s] driver: %s updated: %s\n  %s\n",
                  infos[i].code, infos[i].state,
                  infos[i].driver[0] ? infos[i].driver : "-",
                  infos[i].updated, infos[i].brief);
    }
    sb_printf(out, "tasks: %d%s\n", shown,
              filter ? " (filtered)" : "");
    if (body.buf) sb_puts(out, body.buf);
    sb_free(&body);
    return 0;
}

static int tool_task_get(TetherConfig *cfg, const Json *args,
                         StrBuf *out, char *summary,
                         size_t summary_len) {
    const char *code = json_get_string(args, "code", NULL);
    if (!code || !*code) {
        sb_puts(out, "task_get: missing required argument 'code'.");
        return 1;
    }
    if (summary && summary_len)
        snprintf(summary, summary_len, "task_get %s", code);
    long num = 0;
    if (!tether_tasks_parse_code(code, &num)) {
        sb_printf(out, "task_get: '%s' is not a task code "
                       "(T-0001, T-0002, ...).", code);
        return 1;
    }
    StrBuf thread;
    sb_init(&thread);
    TetherTaskInfo info;
    int rc = tether_tasks_load(cfg->data_dir, code, &info, &thread);
    if (rc != TETHER_TASK_OK) {
        sb_free(&thread);
        sb_printf(out, "task_get: %s.", store_err_text(rc));
        return 1;
    }
    sb_printf(out, "task: %s\nstate: %s\ndriver: %s\ncreated: %s\n"
                   "updated: %s\nattachments: %d\n",
              info.code, info.state,
              info.driver[0] ? info.driver : "-", info.created,
              info.updated, info.attachments);
    if (info.attachments > 0) {
        StrBuf list;
        sb_init(&list);
        tether_tasks_list_attachments(cfg->data_dir, code, &list);
        if (list.buf) sb_puts(out, list.buf);
        sb_free(&list);
    }
    sb_puts(out, "--- thread ---\n");
    if (thread.buf) {
        if (thread.len > TASK_THREAD_RENDER_CAP) {
            sb_putn(out, thread.buf, TASK_THREAD_RENDER_CAP);
            sb_printf(out, "\n[thread truncated at %d bytes for "
                           "this result; the full thread is in "
                           "the task's task.jsonl]\n",
                      TASK_THREAD_RENDER_CAP);
        } else {
            sb_puts(out, thread.buf);
        }
    }
    sb_free(&thread);
    return 0;
}

static int tool_task_reply(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    const char *code = json_get_string(args, "code", NULL);
    if (!code || !*code) {
        sb_puts(out, "task_reply: missing required argument 'code'.");
        return 1;
    }
    const char *text = json_get_string(args, "text", NULL);
    if (!text) {
        sb_puts(out, "task_reply: missing required argument 'text'.");
        return 1;
    }
    const char *kind = json_get_string(args, "kind", "followup");
    const char *role = NULL;
    if (strcmp(kind, "followup") == 0) role = "followup";
    else if (strcmp(kind, "answer") == 0) role = "answer";
    else {
        sb_printf(out, "task_reply: unknown kind '%s' (followup or "
                       "answer).", kind);
        return 1;
    }
    long num = 0;
    if (!tether_tasks_parse_code(code, &num)) {
        sb_printf(out, "task_reply: '%s' is not a task code "
                       "(T-0001, T-0002, ...).", code);
        return 1;
    }
    char subject[256];
    snprintf(subject, sizeof subject, "task_reply %s", code);
    if (summary && summary_len)
        tether_oneline(summary, summary_len, subject, 160);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    const char *att_name = NULL, *att_text = NULL;
    if (!attachment_args_ok(args, out, &att_name, &att_text))
        return 1;

    int rc = tether_tasks_append_message(cfg->data_dir, code, role,
                                         origin ? origin : "", text);
    if (rc != TETHER_TASK_OK) {
        sb_printf(out, "task_reply: %s.", store_err_text(rc));
        return 1;
    }
    if (att_name) {
        rc = tether_tasks_attach(cfg->data_dir, code, att_name,
                                 att_text);
        if (rc != TETHER_TASK_OK) {
            sb_printf(out, "%s: the %s was recorded, but the "
                           "attachment was not saved: %s.", code,
                      role, store_err_text(rc));
            return 1;
        }
    }
    TetherTaskInfo info;
    if (tether_tasks_load(cfg->data_dir, code, &info, NULL) ==
        TETHER_TASK_OK)
        sb_printf(out, "%s: %s recorded (state: %s).", code, role,
                  info.state);
    else
        sb_printf(out, "%s: %s recorded.", code, role);
    return 0;
}

static int tool_task_close(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    const char *code = json_get_string(args, "code", NULL);
    if (!code || !*code) {
        sb_puts(out, "task_close: missing required argument 'code'.");
        return 1;
    }
    long num = 0;
    if (!tether_tasks_parse_code(code, &num)) {
        sb_printf(out, "task_close: '%s' is not a task code "
                       "(T-0001, T-0002, ...).", code);
        return 1;
    }
    char subject[256];
    snprintf(subject, sizeof subject, "task_close %s", code);
    if (summary && summary_len)
        tether_oneline(summary, summary_len, subject, 160);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    int rc = tether_tasks_close(cfg->data_dir, code);
    if (rc == TETHER_TASK_CLOSED) {
        sb_printf(out, "task_close: %s is already closed.", code);
        return 1;
    }
    if (rc != TETHER_TASK_OK) {
        sb_printf(out, "task_close: %s.", store_err_text(rc));
        return 1;
    }
    sb_printf(out, "%s: closed. The task, its thread, and its "
                   "files stay on disk and readable.", code);
    return 0;
}

int tether_tasks_tool_call(TetherConfig *cfg, const char *origin,
                           const char *name, const Json *args,
                           StrBuf *out,
                           char *summary, size_t summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;
    if (strcmp(name, "task_create") == 0)
        return tool_task_create(cfg, origin, args, out, summary,
                                summary_len);
    if (strcmp(name, "task_list") == 0)
        return tool_task_list(cfg, args, out, summary, summary_len);
    if (strcmp(name, "task_get") == 0)
        return tool_task_get(cfg, args, out, summary, summary_len);
    if (strcmp(name, "task_reply") == 0)
        return tool_task_reply(cfg, origin, args, out, summary,
                               summary_len);
    if (strcmp(name, "task_close") == 0)
        return tool_task_close(cfg, origin, args, out, summary,
                               summary_len);
    return -1;
}
