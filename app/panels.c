/* panels.c - Area D: the workspace panels. See panels.h.
 *
 * Implementation notes:
 * - All drawing goes through draw.h primitives only. No new draw
 *   primitive was needed; the one gap found (no text-width measure,
 *   no per-line clipping control beyond clip rects) is worked around
 *   with clip regions and is recorded as a request in
 *   docs/integration-d.md, not patched here (draw.h is Area C's pen).
 * - Directory walking and journal reading are stdio plus the
 *   platform directory call (dirent on POSIX, FindFirstFileW on
 *   Win32), so the module compiles and its separable logic is
 *   unit-tested natively on the bench.
 * - The .git directory is skipped in the Files tree: it is not
 *   workspace content and it dwarfs everything else.
 */

#include "panels.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"
#include "session.h"
#include "../server/core.h"
#include "../server/json.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#endif

/* ---------- palette (the values main.c already uses; no new
 * colors are introduced by this area - the refined palette is
 * Area F's app/palette.h, adopted by the coordinator) ---------- */
static const MtColor COL_CARD = MT_COLOR(24, 33, 48);
static const MtColor COL_CARD_SEL = MT_COLOR(29, 44, 66);
static const MtColor COL_BORDER = MT_COLOR(38, 49, 63);
static const MtColor COL_TEXT = MT_COLOR(230, 237, 243);
static const MtColor COL_DIM = MT_COLOR(139, 152, 165);
static const MtColor COL_ACCENT = MT_COLOR(76, 154, 255);
static const MtColor COL_WHITE = MT_COLOR(255, 255, 255);
static const MtColor COL_REFUSAL = MT_COLOR(232, 120, 120);

/* ---------- limits ---------- */
#define MAX_SESSIONS 128
#define MAX_FILES 1024
#define MAX_JOURNAL 1024
#define MAX_HITS 1200
#define MAX_DEPTH 6
#define JOURNAL_READ_CAP (1024 * 1024)
#define ROW_SESSION_H 46.0f
#define ROW_FILE_H 20.0f

/* ---------- state ---------- */

typedef struct {
    char name[256];
    char rel[1024]; /* path relative to repo_dir, '/' separated */
    int is_dir;
    int depth;
    int collapsed;
    long size;
} FileEntry;

typedef struct {
    PanelsJournalEntry e;
    int seq; /* stable tie-break for equal timestamps */
} JournalSlot;

typedef struct {
    float x, y, w, h;
    int kind;  /* HIT_* */
    int index; /* session index, or FileEntry index */
} Hit;

enum { HIT_NEW_SESSION = 1, HIT_SESSION_ROW, HIT_FILE_ROW,
       HIT_TASK_ROW, HIT_TASK_REPLY };

static PanelsView g_view = PANELS_VIEW_SESSIONS;

/* sessions */
static MtSessionInfo g_sessions[MAX_SESSIONS];
static int g_session_count = 0;
static int g_sess_sel = 0;
static int g_sess_scroll = 0;   /* first visible row */
static int g_sess_visible = 1;  /* rows that fit, from last paint */

/* files */
static char g_repo_dir[TETHER_PATH_MAX] = "";
static int g_repo_state = 0; /* 0 unset, 1 ok, 2 missing/not a dir */
static FileEntry g_files[MAX_FILES];
static int g_file_count = 0;
static int g_vis[MAX_FILES]; /* visible entry indices, last paint */
static int g_vis_count = 0;
static int g_file_sel = 0;    /* index into g_vis */
static int g_file_scroll = 0; /* first visible row into g_vis */
static int g_file_visible = 1;
/* the open file */
static char g_open_rel[1024] = "";
static PanelsFileRead g_open_result = PANELS_FILE_OK;
static long g_open_size = 0;
static int g_open_loaded = 0;
static char *g_file_buf = NULL;              /* PANELS_FILE_MAX_BYTES+1 */
#define MAX_FILE_LINES 32768
static int g_line_off[MAX_FILE_LINES];       /* line start offsets */
static int g_line_count = 0;
static int g_view_scroll = 0;                /* first visible line */
static int g_view_visible = 1;
/* Last paint's Files sub-area rects, so panels_wheel_at can route
 * the wheel to the tree or the viewer by the pointer's position. */
static float g_list_rx = 0, g_list_ry = 0, g_list_rw = 0, g_list_rh = 0;
static float g_view_rx = 0, g_view_ry = 0, g_view_rw = 0, g_view_rh = 0;

/* The viewer's last page is a full page (see paint_sessions). */
static int view_max_scroll(void) {
    int m = g_line_count - g_view_visible;
    return m < 0 ? 0 : m;
}

/* journals */
static char g_data_dir[TETHER_PATH_MAX] = "";
static JournalSlot g_journal[MAX_JOURNAL];
static int g_journal_count = 0;
static float g_jscroll[4] = {0, 0, 0, 0};    /* per journal-ish view */
static int g_jfollow[4] = {1, 1, 1, 1};      /* stick to newest (bottom) */
static float g_jtotal = 0;                   /* total height, last paint */
static float g_jview_h = 100;                /* region height, last paint */

/* tasks */
#define MAX_TASKS 256
#define MAX_TASK_EVENTS 512
#define ROW_TASK_H 40.0f
static PanelsTaskSummary g_tasks[MAX_TASKS];
static int g_task_count = 0;
static int g_task_sel = 0;
static int g_task_scroll = 0;    /* first visible row */
static int g_task_visible = 1;
/* the selected task's thread */
static PanelsTaskEvent g_thread[MAX_TASK_EVENTS];
static int g_thread_count = 0;
static char g_thread_code[16] = "";
static float g_thread_scroll_px = 0;
static float g_thread_total = 0;
static float g_thread_view_h = 100;
static int g_thread_follow = 1;  /* stick to newest (bottom) */
/* Last paint's Tasks sub-area rects, for wheel routing (the
 * Files view's pattern). */
static float g_tlist_rx = 0, g_tlist_ry = 0, g_tlist_rw = 0,
             g_tlist_rh = 0;
static float g_thread_rx = 0, g_thread_ry = 0, g_thread_rw = 0,
             g_thread_rh = 0;

/* hits from the last paint */
static Hit g_hits[MAX_HITS];
static int g_hit_count = 0;

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return 0;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nl) return 1;
    }
    return 0;
}

static int starts_ci(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix))
            return 0;
        s++;
        prefix++;
    }
    return 1;
}

/* ---------- separable logic: journal parsing ---------- */

static void copy_field(char *dst, size_t cap, const char *begin,
                       const char *end) {
    size_t n = (size_t)(end - begin);
    if (n >= cap) n = cap - 1;
    memcpy(dst, begin, n);
    dst[n] = '\0';
}

int panels_parse_journal_line(const char *line, const char *source,
                              PanelsJournalEntry *out) {
    if (!line || !out) return 0;
    memset(out, 0, sizeof *out);
    copy_str(out->source, sizeof out->source, source ? source : "");

    /* Trim trailing newline / carriage return and surrounding space
     * for emptiness purposes, without mutating the caller's line. */
    const char *begin = line;
    while (*begin == ' ' || *begin == '\t') begin++;
    const char *end = begin + strlen(begin);
    while (end > begin && (end[-1] == '\n' || end[-1] == '\r' ||
                           end[-1] == ' ' || end[-1] == '\t'))
        end--;
    if (end == begin) return 0;

    /* Split on tabs into at most 4 fields: ts, tool, args, result.
     * A first field that does not look timestamp-shaped (no '-' or
     * no digit) means the whole line is unstructured text. */
    const char *tab1 = NULL;
    for (const char *p = begin; p < end; p++)
        if (*p == '\t') { tab1 = p; break; }
    int ts_shaped = 0;
    if (tab1) {
        int has_dash = 0, has_digit = 0;
        for (const char *p = begin; p < tab1; p++) {
            if (*p == '-') has_dash = 1;
            if (isdigit((unsigned char)*p)) has_digit = 1;
        }
        ts_shaped = has_dash && has_digit;
    }
    if (!tab1 || !ts_shaped) {
        copy_field(out->args, sizeof out->args, begin, end);
        return 1;
    }
    copy_field(out->ts, sizeof out->ts, begin, tab1);

    const char *f2 = tab1 + 1;
    const char *tab2 = NULL;
    for (const char *p = f2; p < end; p++)
        if (*p == '\t') { tab2 = p; break; }
    if (!tab2) {
        copy_field(out->tool, sizeof out->tool, f2, end);
        return 1;
    }
    copy_field(out->tool, sizeof out->tool, f2, tab2);

    const char *f3 = tab2 + 1;
    const char *tab3 = NULL;
    for (const char *p = f3; p < end; p++)
        if (*p == '\t') { tab3 = p; break; }
    if (!tab3) {
        copy_field(out->args, sizeof out->args, f3, end);
        return 1;
    }
    copy_field(out->args, sizeof out->args, f3, tab3);
    copy_field(out->result, sizeof out->result, tab3 + 1, end);
    return 1;
}

int panels_journal_load_file(const char *path, const char *source,
                             PanelsJournalEntry *out, int max) {
    if (!path || !out || max <= 0) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    /* Bounded read: if the journal ever grows past the cap, only
     * the newest tail is considered. */
    if (fseek(f, 0, SEEK_END) == 0) {
        long size = ftell(f);
        if (size > JOURNAL_READ_CAP) {
            fseek(f, size - JOURNAL_READ_CAP, SEEK_SET);
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') { /* drop partial */ }
        } else {
            fseek(f, 0, SEEK_SET);
        }
    }
    int count = 0;
    char *line = (char *)malloc(8192);
    if (!line) {
        fclose(f);
        return 0;
    }
    while (count < max && fgets(line, 8192, f)) {
        if (panels_parse_journal_line(line, source, &out[count]))
            count++;
    }
    free(line);
    fclose(f);
    return count;
}

int panels_journal_entry_is_activity(const PanelsJournalEntry *e) {
    if (!e) return 0;
    if (strcmp(e->source, "tether") != 0) return 0;
    if (e->tool[0] == '\0' || strcmp(e->tool, "-") == 0) return 0;
    if (strcmp(e->tool, "server") == 0) return 0;
    return 1;
}

int panels_journal_entry_is_refusal(const PanelsJournalEntry *e) {
    if (!e) return 0;
    if (contains_ci(e->result, "refus") || contains_ci(e->args, "refus"))
        return 1;
    if (contains_ci(e->result, "PENDING") || contains_ci(e->args, "PENDING"))
        return 1;
    if (starts_ci(e->result, "error")) return 1;
    return 0;
}

/* ---------- separable logic: the task log ---------- */

/* Read a whole small file (the task log cap matches the
 * server's own fold cap, 8 MiB; past it only the newest tail is
 * considered, the journal loader's bounded discipline). */
#define TASK_LOG_READ_CAP (8 * 1024 * 1024)
static char *read_task_log(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long start = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long size = ftell(f);
        if (size > TASK_LOG_READ_CAP) start = size - TASK_LOG_READ_CAP;
        fseek(f, start, SEEK_SET);
    }
    size_t cap = 1 << 16, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (len + 8192 + 1 > cap) {
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
        }
        size_t n = fread(buf + len, 1, 8192, f);
        if (n == 0) break;
        len += n;
    }
    fclose(f);
    buf[len] = '\0';
    /* A tail read can start mid-line: drop the partial first
     * line, like the journal loader. */
    if (start > 0) {
        char *nl = strchr(buf, '\n');
        if (nl) memmove(buf, nl + 1, strlen(nl + 1) + 1);
    }
    return buf;
}

int panels_task_parse_line(const char *line, PanelsTaskEvent *out) {
    if (!line || !out) return 0;
    memset(out, 0, sizeof *out);
    char err[64];
    Json *obj = json_parse(line, err, sizeof err);
    if (!obj) return 0;
    if (obj->type != JSON_OBJECT) { json_free(obj); return 0; }
    const char *event = json_get_string(obj, "event", NULL);
    if (!event) { json_free(obj); return 0; }
    copy_str(out->kind, sizeof out->kind, event);
    copy_str(out->ts, sizeof out->ts,
             json_get_string(obj, "ts", ""));
    if (strcmp(event, "created") == 0) {
        copy_str(out->label, sizeof out->label,
                 json_get_string(obj, "driver", ""));
        copy_str(out->text, sizeof out->text,
                 json_get_string(obj, "brief", ""));
    } else if (strcmp(event, "message") == 0) {
        const char *role = json_get_string(obj, "role", "");
        const char *label = json_get_string(obj, "label", "");
        if (label && *label)
            snprintf(out->label, sizeof out->label, "%s %s", role,
                     label);
        else
            copy_str(out->label, sizeof out->label, role);
        copy_str(out->text, sizeof out->text,
                 json_get_string(obj, "text", ""));
    } else if (strcmp(event, "state") == 0) {
        copy_str(out->label, sizeof out->label,
                 json_get_string(obj, "state", ""));
        copy_str(out->text, sizeof out->text,
                 json_get_string(obj, "note", ""));
    } else if (strcmp(event, "attachment") == 0) {
        copy_str(out->label, sizeof out->label,
                 json_get_string(obj, "name", ""));
        double bytes = json_get_number(obj, "bytes", 0);
        snprintf(out->text, sizeof out->text, "%lld bytes",
                 (long long)bytes);
    } else if (strcmp(event, "note") == 0) {
        copy_str(out->text, sizeof out->text,
                 json_get_string(obj, "text", ""));
    } else {
        json_free(obj);
        return 0;
    }
    json_free(obj);
    return 1;
}

int panels_task_load_file(const char *path, PanelsTaskEvent *out,
                          int max) {
    if (!path || !out || max <= 0) return 0;
    char *text = read_task_log(path);
    if (!text) return 0;
    int count = 0;
    char *p = text;
    while (*p && count < max) {
        char *nl = strchr(p, '\n');
        size_t linelen = nl ? (size_t)(nl - p) : strlen(p);
        if (linelen > 0) {
            /* Parse a NUL-terminated copy: a line can be long
             * (an answer up to the server's cap). */
            char *line = (char *)malloc(linelen + 1);
            if (!line) break;
            memcpy(line, p, linelen);
            line[linelen] = '\0';
            if (panels_task_parse_line(line, &out[count])) count++;
            free(line);
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(text);
    return count;
}

int panels_task_summarize_file(const char *path, const char *code,
                               PanelsTaskSummary *out) {
    if (!path || !out) return 0;
    memset(out, 0, sizeof *out);
    copy_str(out->code, sizeof out->code, code ? code : "");
    PanelsTaskEvent *events = (PanelsTaskEvent *)malloc(
        sizeof(PanelsTaskEvent) * 512);
    if (!events) return 0;
    int n = panels_task_load_file(path, events, 512);
    int saw_created = 0;
    for (int i = 0; i < n; i++) {
        PanelsTaskEvent *e = &events[i];
        if (e->ts[0]) copy_str(out->updated, sizeof out->updated, e->ts);
        if (strcmp(e->kind, "created") == 0) {
            saw_created = 1;
            copy_str(out->state, sizeof out->state, "open");
            copy_str(out->driver, sizeof out->driver, e->label);
            /* The brief's first line is the display form. */
            copy_str(out->brief, sizeof out->brief, e->text);
            char *nl = strchr(out->brief, '\n');
            if (nl) *nl = '\0';
        } else if (strcmp(e->kind, "state") == 0) {
            /* State comes from state events alone, exactly the
             * server's fold; an answer message is always paired
             * with one by the writers. */
            copy_str(out->state, sizeof out->state, e->label);
        } else if (strcmp(e->kind, "attachment") == 0) {
            out->attachments++;
        }
    }
    free(events);
    return saw_created;
}

/* ---------- separable logic: file classification / bounded read --- */

int panels_text_is_binary(const unsigned char *data, size_t len) {
    if (!data) return 0;
    for (size_t i = 0; i < len; i++)
        if (data[i] == 0) return 1;
    return 0;
}

PanelsFileRead panels_read_text_file(const char *path, char *buf,
                                     size_t cap, long *out_size) {
    if (out_size) *out_size = -1;
    if (!path || !buf || cap < 2) return PANELS_FILE_UNREADABLE;
    buf[0] = '\0';
    struct stat st;
    if (stat(path, &st) != 0) return PANELS_FILE_UNREADABLE;
    if (out_size) *out_size = (long)st.st_size;
    if (st.st_size > PANELS_FILE_MAX_BYTES) return PANELS_FILE_TOO_LARGE;
    FILE *f = fopen(path, "rb");
    if (!f) return PANELS_FILE_UNREADABLE;
    size_t want = (size_t)st.st_size;
    if (want > cap - 1) want = cap - 1;
    size_t n = fread(buf, 1, want, f);
    fclose(f);
    buf[n] = '\0';
    if (panels_text_is_binary((const unsigned char *)buf, n))
        return PANELS_FILE_BINARY;
    return PANELS_FILE_OK;
}

/* ---------- the repo tree ---------- */

typedef struct {
    char name[256];
    int is_dir;
    long size;
} DirItem;

static int dir_item_cmp(const void *a, const void *b) {
    const DirItem *da = (const DirItem *)a;
    const DirItem *db = (const DirItem *)b;
    if (da->is_dir != db->is_dir) return da->is_dir ? -1 : 1;
    /* Case-insensitive name order, for a stable tree on any OS. */
    const unsigned char *pa = (const unsigned char *)da->name;
    const unsigned char *pb = (const unsigned char *)db->name;
    while (*pa && *pb) {
        int ca = tolower(*pa), cb = tolower(*pb);
        if (ca != cb) return ca - cb;
        pa++;
        pb++;
    }
    return (int)*pa - (int)*pb;
}

static void join_rel(char *out, size_t cap, const char *rel,
                     const char *name) {
    if (rel && *rel)
        snprintf(out, cap, "%s/%s", rel, name);
    else
        snprintf(out, cap, "%s", name);
}

static void full_path(char *out, size_t cap, const char *rel) {
#ifdef _WIN32
    /* The server core hands out backslash-joined paths on Windows;
     * repo_dir comes from config and may use either separator. Use
     * '/' here: Win32 file APIs accept it. */
    if (rel && *rel)
        snprintf(out, cap, "%s/%s", g_repo_dir, rel);
    else
        snprintf(out, cap, "%s", g_repo_dir);
#else
    if (rel && *rel)
        snprintf(out, cap, "%s/%s", g_repo_dir, rel);
    else
        snprintf(out, cap, "%s", g_repo_dir);
#endif
}

/* List one directory (rel, "" for the root) into items. Returns the
 * count, sorted directories-first then by name. */
static int list_one_dir(const char *rel, DirItem *items, int max) {
    char full[TETHER_PATH_MAX];
    full_path(full, sizeof full, rel);
    int count = 0;
#ifdef _WIN32
    char pat[TETHER_PATH_MAX];
    snprintf(pat, sizeof pat, "%s/*", full);
    wchar_t wpat[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 1024) == 0) return 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wpat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (count >= max) break;
        char name[256];
        WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name,
                            sizeof name, NULL, NULL);
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
            strcmp(name, ".git") == 0)
            continue;
        DirItem *it = &items[count];
        copy_str(it->name, sizeof it->name, name);
        it->is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        it->size = (long)fd.nFileSizeLow;
        count++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR *dir = opendir(full);
    if (!dir) return 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (count >= max) break;
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0 ||
            strcmp(de->d_name, ".git") == 0)
            continue;
        char child_rel[1024];
        join_rel(child_rel, sizeof child_rel, rel, de->d_name);
        char child_full[TETHER_PATH_MAX];
        full_path(child_full, sizeof child_full, child_rel);
        struct stat st;
        if (stat(child_full, &st) != 0) continue;
        DirItem *it = &items[count];
        copy_str(it->name, sizeof it->name, de->d_name);
        it->is_dir = S_ISDIR(st.st_mode);
        it->size = (long)st.st_size;
        count++;
    }
    closedir(dir);
#endif
    qsort(items, (size_t)count, sizeof(DirItem), dir_item_cmp);
    return count;
}

static void walk(const char *rel, int depth) {
    if (g_file_count >= MAX_FILES || depth > MAX_DEPTH) return;
    DirItem items[256];
    int n = list_one_dir(rel, items, 256);
    for (int i = 0; i < n && g_file_count < MAX_FILES; i++) {
        FileEntry *e = &g_files[g_file_count];
        memset(e, 0, sizeof *e);
        copy_str(e->name, sizeof e->name, items[i].name);
        join_rel(e->rel, sizeof e->rel, rel, items[i].name);
        e->is_dir = items[i].is_dir;
        e->depth = depth;
        e->size = items[i].size;
        g_file_count++;
        if (items[i].is_dir && depth < MAX_DEPTH) {
            char sub[1024];
            copy_str(sub, sizeof sub, e->rel);
            walk(sub, depth + 1);
        }
    }
}

static void rebuild_tree(void) {
    g_file_count = 0;
    g_vis_count = 0;
    g_file_sel = 0;
    g_file_scroll = 0;
    if (g_repo_state != 1) return;
    walk("", 0);
}

/* Visible rows under the collapse rules: a row is hidden when any
 * ancestor directory above it is collapsed. Entries are stored in
 * preorder, so a running skip-depth is enough. */
static void compute_visible(void) {
    g_vis_count = 0;
    int skip_depth = -1;
    for (int i = 0; i < g_file_count; i++) {
        FileEntry *e = &g_files[i];
        if (skip_depth >= 0 && e->depth > skip_depth) continue;
        skip_depth = -1;
        g_vis[g_vis_count++] = i;
        if (e->is_dir && e->collapsed) skip_depth = e->depth;
    }
    if (g_file_sel >= g_vis_count) g_file_sel = g_vis_count > 0 ? g_vis_count - 1 : 0;
    if (g_file_sel < 0) g_file_sel = 0;
}

/* ---------- the open file's line index ---------- */

static void build_lines(void) {
    g_line_count = 0;
    g_view_scroll = 0;
    if (!g_file_buf || g_open_result != PANELS_FILE_OK) return;
    int cap = (int)(sizeof g_line_off / sizeof g_line_off[0]);
    g_line_off[g_line_count++] = 0;
    for (int i = 0; g_file_buf[i] && g_line_count < cap; i++) {
        if (g_file_buf[i] == '\n') {
            g_file_buf[i] = '\0';
            /* Drop a CR left by CRLF line endings. */
            if (i > 0 && g_file_buf[i - 1] == '\r') g_file_buf[i - 1] = '\0';
            g_line_off[g_line_count++] = i + 1;
        }
    }
    /* A trailing newline leaves a final empty line; drop it. */
    if (g_line_count > 1 && g_file_buf[g_line_off[g_line_count - 1]] == '\0')
        g_line_count--;
}

static void open_file(int entry_index) {
    FileEntry *e = &g_files[entry_index];
    copy_str(g_open_rel, sizeof g_open_rel, e->rel);
    char full[TETHER_PATH_MAX];
    full_path(full, sizeof full, e->rel);
    if (!g_file_buf)
        g_file_buf = (char *)malloc(PANELS_FILE_MAX_BYTES + 1);
    if (!g_file_buf) {
        g_open_result = PANELS_FILE_UNREADABLE;
        g_open_loaded = 1;
        return;
    }
    g_open_result = panels_read_text_file(full, g_file_buf,
                                          PANELS_FILE_MAX_BYTES + 1,
                                          &g_open_size);
    g_open_loaded = 1;
    build_lines();
}

/* ---------- journals ---------- */

static int journal_cmp(const void *a, const void *b) {
    const JournalSlot *sa = (const JournalSlot *)a;
    const JournalSlot *sb = (const JournalSlot *)b;
    int c = strcmp(sa->e.ts, sb->e.ts);
    if (c != 0) return c;
    return sa->seq - sb->seq;
}

static void reload_journals(void) {
    /* Load into the entry array directly through a scratch of the
     * same shape the public loader fills. */
    static PanelsJournalEntry scratch[MAX_JOURNAL];
    int n = 0;
    if (g_data_dir[0]) {
        char path[TETHER_PATH_MAX + 64];
        snprintf(path, sizeof path, "%s/tether.journal", g_data_dir);
        n += panels_journal_load_file(path, "tether", scratch + n,
                                      MAX_JOURNAL - n);
        snprintf(path, sizeof path, "%s/app.journal", g_data_dir);
        n += panels_journal_load_file(path, "app", scratch + n,
                                      MAX_JOURNAL - n);
    }
    for (int i = 0; i < n; i++) {
        g_journal[i].e = scratch[i];
        g_journal[i].seq = i;
    }
    /* Newest last: ISO timestamps sort lexicographically; entries
     * with no timestamp (unstructured lines) keep file order at the
     * front through the seq tie-break against the empty string. */
    qsort(g_journal, (size_t)n, sizeof(JournalSlot), journal_cmp);
    g_journal_count = n;
    g_jfollow[PANELS_VIEW_JOURNAL] = 1;
    g_jfollow[PANELS_VIEW_ACTIVITY] = 1;
}

/* ---------- tasks ---------- */

/* List the subdirectories of <data_dir>/tasks (the task codes),
 * sorted by name, which is code order. */
static int list_task_dirs(DirItem *items, int max) {
    char full[TETHER_PATH_MAX + 64];
    snprintf(full, sizeof full, "%s/tasks", g_data_dir);
    int count = 0;
#ifdef _WIN32
    char pat[TETHER_PATH_MAX + 64];
    snprintf(pat, sizeof pat, "%s/*", full);
    wchar_t wpat[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 1024) == 0)
        return 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wpat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (count >= max) break;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        char name[256];
        WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name,
                            sizeof name, NULL, NULL);
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            continue;
        DirItem *it = &items[count];
        copy_str(it->name, sizeof it->name, name);
        it->is_dir = 1;
        it->size = 0;
        count++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR *dir = opendir(full);
    if (!dir) return 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (count >= max) break;
        if (strcmp(de->d_name, ".") == 0 ||
            strcmp(de->d_name, "..") == 0)
            continue;
        char child[TETHER_PATH_MAX + 320];
        snprintf(child, sizeof child, "%s/%s", full, de->d_name);
        struct stat st;
        if (stat(child, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        DirItem *it = &items[count];
        copy_str(it->name, sizeof it->name, de->d_name);
        it->is_dir = 1;
        it->size = 0;
        count++;
    }
    closedir(dir);
#endif
    qsort(items, (size_t)count, sizeof(DirItem), dir_item_cmp);
    return count;
}

static void load_thread(const char *code) {
    char path[TETHER_PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/tasks/%s/task.jsonl", g_data_dir,
             code);
    g_thread_count = panels_task_load_file(path, g_thread,
                                           MAX_TASK_EVENTS);
    copy_str(g_thread_code, sizeof g_thread_code, code);
}

static void select_task(int index) {
    if (index < 0 || index >= g_task_count) return;
    if (index == g_task_sel &&
        strcmp(g_thread_code, g_tasks[index].code) == 0)
        return;
    g_task_sel = index;
    g_thread_follow = 1;
    g_thread_scroll_px = 0;
    load_thread(g_tasks[index].code);
}

static void reload_tasks(void) {
    char keep[16] = "";
    if (g_task_count > 0)
        copy_str(keep, sizeof keep, g_tasks[g_task_sel].code);
    DirItem items[256];
    int n = g_data_dir[0] ? list_task_dirs(items, 256) : 0;
    g_task_count = 0;
    for (int i = 0; i < n && g_task_count < MAX_TASKS; i++) {
        char path[TETHER_PATH_MAX + 64];
        snprintf(path, sizeof path, "%s/tasks/%s/task.jsonl",
                 g_data_dir, items[i].name);
        PanelsTaskSummary s;
        if (panels_task_summarize_file(path, items[i].name, &s))
            g_tasks[g_task_count++] = s;
    }
    if (g_task_count == 0) {
        g_task_sel = 0;
        g_thread_count = 0;
        g_thread_code[0] = '\0';
        return;
    }
    g_task_sel = 0;
    for (int i = 0; i < g_task_count; i++)
        if (strcmp(g_tasks[i].code, keep) == 0) g_task_sel = i;
    /* Reload the selected thread in place (scroll preserved);
     * a different selected code resets the thread scroll. */
    if (strcmp(g_thread_code, g_tasks[g_task_sel].code) != 0) {
        g_thread_follow = 1;
        g_thread_scroll_px = 0;
    }
    load_thread(g_tasks[g_task_sel].code);
}

/* ---------- lifecycle ---------- */

void panels_init(void) {
    g_repo_dir[0] = '\0';
    if (mt_config_get("repo_dir", g_repo_dir, sizeof g_repo_dir)) {
        struct stat st;
        g_repo_state = (stat(g_repo_dir, &st) == 0 && S_ISDIR(st.st_mode))
                           ? 1
                           : 2;
    } else {
        g_repo_state = 0;
    }
    g_data_dir[0] = '\0';
    tether_data_dir(g_data_dir, sizeof g_data_dir);
    panels_refresh();
}

void panels_shutdown(void) {
    free(g_file_buf);
    g_file_buf = NULL;
}

void panels_refresh(void) {
    /* Sessions: the section 5 contract returns newest first; the
     * list is displayed in exactly the order returned. */
    g_session_count = mt_session_list(g_sessions, MAX_SESSIONS);
    if (g_session_count < 0) g_session_count = 0;
    if (g_sess_sel >= g_session_count)
        g_sess_sel = g_session_count > 0 ? g_session_count - 1 : 0;
    /* repo_dir may have been edited in Settings since init. */
    char rd[TETHER_PATH_MAX];
    if (mt_config_get("repo_dir", rd, sizeof rd)) {
        if (strcmp(rd, g_repo_dir) != 0) {
            copy_str(g_repo_dir, sizeof g_repo_dir, rd);
            struct stat st;
            g_repo_state = (stat(g_repo_dir, &st) == 0 && S_ISDIR(st.st_mode))
                               ? 1
                               : 2;
            g_open_loaded = 0;
            g_open_rel[0] = '\0';
        }
    }
    rebuild_tree();
    compute_visible();
    reload_journals();
    reload_tasks();
}

void panels_set_view(PanelsView view) {
    if (view < PANELS_VIEW_SESSIONS || view > PANELS_VIEW_TASKS) return;
    if (view != g_view) {
        g_view = view;
        panels_refresh();
    }
}

PanelsView panels_get_view(void) { return g_view; }

/* ---------- painting ---------- */

static void add_hit(float x, float y, float w, float h, int kind,
                    int index) {
    if (g_hit_count >= MAX_HITS) return;
    Hit *hit = &g_hits[g_hit_count++];
    hit->x = x;
    hit->y = y;
    hit->w = w;
    hit->h = h;
    hit->kind = kind;
    hit->index = index;
}

/* Panel header: title left, optional hint right. Returns the y
 * below the header rule. */
static float paint_header(MtDraw *d, float x, float y, float w,
                          const char *title, const char *hint) {
    mt_draw_text(d, title, x, y + 2.0f, w, 20.0f, 15.0f, COL_TEXT, 1);
    if (hint)
        mt_draw_text(d, hint, x, y + 4.0f, w, 16.0f, 11.0f, COL_DIM, 0);
    float ry = y + 26.0f;
    mt_draw_fill_rect(d, x, ry, w, 1.0f, COL_BORDER);
    return ry + 10.0f;
}

static void paint_message(MtDraw *d, float x, float y, float w,
                          const char *text) {
    mt_draw_text(d, text, x, y, w, 120.0f, 13.0f, COL_DIM, 0);
}

static void paint_sessions(MtDraw *d, float x, float y, float w,
                           float h) {
    /* New session affordance, top right. */
    float btn_w = 118.0f, btn_h = 28.0f;
    float bx = x + w - btn_w, by = y;
    mt_draw_fill_round_rect(d, bx, by, btn_w, btn_h, 7.0f, COL_ACCENT);
    mt_draw_text(d, "New session", bx + 14.0f, by + 6.0f, btn_w - 8.0f,
                 16.0f, 12.5f, COL_WHITE, 1);
    add_hit(bx, by, btn_w, btn_h, HIT_NEW_SESSION, -1);

    float top = paint_header(d, x, y, w - btn_w - 12.0f, "Sessions",
                             NULL);
    (void)h;
    if (g_session_count == 0) {
        paint_message(d, x, top, w,
                      "No sessions yet. New session starts one; "
                      "sessions are stored as .jsonl files in the "
                      "data directory's sessions folder.");
        return;
    }
    float avail = (y + h) - top;
    int visible = (int)(avail / (ROW_SESSION_H + 6.0f));
    if (visible < 1) visible = 1;
    g_sess_visible = visible;
    if (g_sess_sel < g_sess_scroll) g_sess_scroll = g_sess_sel;
    if (g_sess_sel >= g_sess_scroll + visible)
        g_sess_scroll = g_sess_sel - visible + 1;
    if (g_sess_scroll < 0) g_sess_scroll = 0;
    /* The last page is a full page: scrolling further only showed
     * blank space below the final row. */
    {
        int max_scroll = g_session_count - visible;
        if (max_scroll < 0) max_scroll = 0;
        if (g_sess_scroll > max_scroll) g_sess_scroll = max_scroll;
    }

    mt_draw_clip_begin(d, x, top, w, avail);
    float ry = top;
    for (int i = g_sess_scroll;
         i < g_session_count && ry < y + h; i++, ry += ROW_SESSION_H + 6.0f) {
        MtSessionInfo *s = &g_sessions[i];
        mt_draw_fill_round_rect(d, x, ry, w, ROW_SESSION_H, 8.0f,
                                i == g_sess_sel ? COL_CARD_SEL : COL_CARD);
        if (i == g_sess_sel)
            mt_draw_stroke_round_rect(d, x, ry, w, ROW_SESSION_H, 8.0f,
                                      COL_ACCENT, 1.0f);
        mt_draw_text(d, s->title[0] ? s->title : "New session",
                     x + 12.0f, ry + 5.0f, w - 24.0f, 16.0f, 13.0f,
                     COL_TEXT, 1);
        char sub[160];
        snprintf(sub, sizeof sub, "%s  ·  %d turn%s  ·  click to load",
                 s->updated[0] ? s->updated : "(no turns yet)",
                 s->turns, s->turns == 1 ? "" : "s");
        mt_draw_text(d, sub, x + 12.0f, ry + 24.0f, w - 24.0f, 14.0f,
                     11.0f, COL_DIM, 0);
        add_hit(x, ry, w, ROW_SESSION_H, HIT_SESSION_ROW, i);
    }
    mt_draw_clip_end(d);
}

static void paint_files(MtDraw *d, float x, float y, float w, float h) {
    float top = paint_header(d, x, y, w, "Files",
                             g_repo_dir[0] ? g_repo_dir : NULL);
    if (g_repo_state == 0) {
        paint_message(d, x, top, w,
                      "No repo directory is configured, so there is "
                      "nothing to browse. Set repo_dir in Settings "
                      "(the muse-tether checkout) and this panel "
                      "lists it.");
        return;
    }
    if (g_repo_state == 2) {
        char msg[1200];
        snprintf(msg, sizeof msg,
                 "The configured repo_dir does not exist or is not "
                 "a directory:\n%s\nFix it in Settings and reopen "
                 "this view.", g_repo_dir);
        paint_message(d, x, top, w, msg);
        return;
    }
    compute_visible();

    float list_w = w * 0.40f;
    float view_x = x + list_w + 14.0f;
    float view_w = w - list_w - 14.0f;
    float avail = (y + h) - top;
    int visible = (int)(avail / ROW_FILE_H);
    if (visible < 1) visible = 1;
    g_file_visible = visible;
    if (g_file_sel < g_file_scroll) g_file_scroll = g_file_sel;
    if (g_file_sel >= g_file_scroll + visible)
        g_file_scroll = g_file_sel - visible + 1;
    if (g_file_scroll < 0) g_file_scroll = 0;
    {
        int max_scroll = g_vis_count - visible;
        if (max_scroll < 0) max_scroll = 0;
        if (g_file_scroll > max_scroll) g_file_scroll = max_scroll;
    }
    g_list_rx = x; g_list_ry = top; g_list_rw = list_w; g_list_rh = avail;
    g_view_rx = view_x; g_view_ry = top; g_view_rw = view_w;
    g_view_rh = avail;

    /* The tree/list. */
    mt_draw_clip_begin(d, x, top, list_w, avail);
    float ry = top;
    for (int vi = g_file_scroll; vi < g_vis_count && ry < y + h;
         vi++, ry += ROW_FILE_H) {
        int ei = g_vis[vi];
        FileEntry *e = &g_files[ei];
        if (vi == g_file_sel)
            mt_draw_fill_round_rect(d, x, ry, list_w, ROW_FILE_H - 2.0f,
                                    4.0f, COL_CARD_SEL);
        char label[320];
        snprintf(label, sizeof label, "%s%s%s",
                 e->is_dir ? (e->collapsed ? "[+] " : "[-] ") : "    ",
                 e->name, e->is_dir ? "/" : "");
        mt_draw_text(d, label, x + 6.0f + (float)e->depth * 14.0f,
                     ry + 2.0f, list_w - (float)e->depth * 14.0f - 6.0f,
                     15.0f, 12.0f, e->is_dir ? COL_ACCENT : COL_TEXT, 0);
        add_hit(x, ry, list_w, ROW_FILE_H, HIT_FILE_ROW, ei);
    }
    mt_draw_clip_end(d);
    mt_draw_fill_rect(d, x + list_w + 6.0f, top, 1.0f, avail, COL_BORDER);

    /* The read-only viewer. */
    if (!g_open_loaded) {
        mt_draw_text(d,
                     "Click a file to read it here. Text files are "
                     "shown read-only; directories expand and "
                     "collapse. Nothing in this panel can edit, "
                     "move, or delete a file.",
                     view_x, top, view_w, 90.0f, 12.5f, COL_DIM, 0);
        return;
    }
    mt_draw_text(d, g_open_rel, view_x, top, view_w, 16.0f, 12.5f,
                 COL_TEXT, 1);
    float vy = top + 22.0f;
    if (g_open_result == PANELS_FILE_BINARY) {
        char msg[128];
        snprintf(msg, sizeof msg,
                 "This file is binary (%ld bytes), so it is not "
                 "shown as text.", g_open_size);
        mt_draw_text(d, msg, view_x, vy, view_w, 60.0f, 12.5f,
                     COL_DIM, 0);
        return;
    }
    if (g_open_result == PANELS_FILE_TOO_LARGE) {
        char msg[160];
        snprintf(msg, sizeof msg,
                 "This file is %ld bytes, over the %d-byte limit "
                 "for the viewer, so it is not loaded.",
                 g_open_size, PANELS_FILE_MAX_BYTES);
        mt_draw_text(d, msg, view_x, vy, view_w, 60.0f, 12.5f,
                     COL_DIM, 0);
        return;
    }
    if (g_open_result == PANELS_FILE_UNREADABLE) {
        mt_draw_text(d, "This file could not be read.", view_x, vy,
                     view_w, 30.0f, 12.5f, COL_DIM, 0);
        return;
    }
    int vlines = (int)(((y + h) - vy) / 16.0f);
    if (vlines < 1) vlines = 1;
    g_view_visible = vlines;
    if (g_view_scroll > view_max_scroll())
        g_view_scroll = view_max_scroll();
    if (g_view_scroll < 0) g_view_scroll = 0;
    mt_draw_clip_begin(d, view_x, vy, view_w, (y + h) - vy);
    float ly = vy;
    for (int li = g_view_scroll; li < g_line_count && ly < y + h;
         li++, ly += 16.0f) {
        mt_draw_text(d, g_file_buf + g_line_off[li], view_x, ly,
                     view_w, 15.0f, 12.0f, COL_TEXT, 0);
    }
    mt_draw_clip_end(d);
}

/* Compose the one display string for a journal entry. */
static void journal_display(const PanelsJournalEntry *e, int activity,
                            char *out, size_t cap) {
    if (activity) {
        snprintf(out, cap, "%s%s  %s  %s  ->  %s",
                 panels_journal_entry_is_refusal(e) ? "REFUSED  " : "",
                 e->ts, e->tool, e->args, e->result);
    } else if (e->ts[0]) {
        snprintf(out, cap, "[%s] %s  %s%s%s%s%s", e->source, e->ts,
                 e->tool, e->args[0] ? "  " : "", e->args,
                 e->result[0] ? "  ->  " : "", e->result);
    } else {
        snprintf(out, cap, "[%s] %s", e->source, e->args);
    }
}

static void paint_journal_like(MtDraw *d, float x, float y, float w,
                               float h, int activity) {
    float top = paint_header(d, x, y, w,
                             activity ? "Activity" : "Journal",
                             activity
                                 ? "tool calls from tether.journal"
                                 : "tether.journal + app.journal, newest last");
    int shown = 0;
    for (int i = 0; i < g_journal_count; i++)
        if (!activity || panels_journal_entry_is_activity(&g_journal[i].e))
            shown++;
    if (shown == 0) {
        paint_message(d, x, top, w,
                      activity
                          ? "No tool calls are recorded yet. When "
                            "the tether server runs a tool, the call "
                            "and its result land here."
                          : "No journal entries yet. The server "
                            "writes tether.journal and the app "
                            "writes app.journal in the data "
                            "directory; both appear here.");
        g_jtotal = 0;
        return;
    }
    float avail = (y + h) - top;
    g_jview_h = avail;
    PanelsView v = activity ? PANELS_VIEW_ACTIVITY : PANELS_VIEW_JOURNAL;

    /* Total height pass, then the visible pass. */
    char buf[1400];
    float total = 0;
    for (int i = 0; i < g_journal_count; i++) {
        const PanelsJournalEntry *e = &g_journal[i].e;
        if (activity && !panels_journal_entry_is_activity(e)) continue;
        journal_display(e, activity, buf, sizeof buf);
        float eh = mt_measure_text(d, buf, w - 16.0f, 12.0f, 0) + 10.0f;
        total += eh + 4.0f;
    }
    g_jtotal = total;
    float max_scroll = total - avail;
    if (max_scroll < 0) max_scroll = 0;
    if (g_jfollow[v]) g_jscroll[v] = max_scroll;
    if (g_jscroll[v] > max_scroll) g_jscroll[v] = max_scroll;
    if (g_jscroll[v] < 0) g_jscroll[v] = 0;

    mt_draw_clip_begin(d, x, top, w, avail);
    float ey = top - g_jscroll[v];
    for (int i = 0; i < g_journal_count; i++) {
        const PanelsJournalEntry *e = &g_journal[i].e;
        if (activity && !panels_journal_entry_is_activity(e)) continue;
        journal_display(e, activity, buf, sizeof buf);
        float eh = mt_measure_text(d, buf, w - 16.0f, 12.0f, 0) + 10.0f;
        if (ey + eh >= top && ey <= y + h) {
            int refusal = panels_journal_entry_is_refusal(e);
            mt_draw_fill_round_rect(d, x, ey, w, eh, 6.0f, COL_CARD);
            mt_draw_text(d, buf, x + 8.0f, ey + 5.0f, w - 16.0f,
                         eh - 6.0f, 12.0f,
                         refusal ? COL_REFUSAL : COL_TEXT, 0);
        }
        ey += eh + 4.0f;
    }
    mt_draw_clip_end(d);
}

/* Compose the one display string for a thread event. */
static void task_display(const PanelsTaskEvent *e, char *out,
                         size_t cap) {
    if (strcmp(e->kind, "created") == 0) {
        snprintf(out, cap, "%s  brief  %s", e->ts, e->text);
    } else if (strcmp(e->kind, "message") == 0) {
        snprintf(out, cap, "%s  %s  %s", e->ts, e->label, e->text);
    } else if (strcmp(e->kind, "state") == 0) {
        snprintf(out, cap, "%s  state: %s%s%s%s", e->ts, e->label,
                 e->text[0] ? " (" : "", e->text, e->text[0] ? ")" : "");
    } else if (strcmp(e->kind, "attachment") == 0) {
        snprintf(out, cap, "%s  file: %s (%s)", e->ts, e->label,
                 e->text);
    } else {
        snprintf(out, cap, "%s  note  %s", e->ts, e->text);
    }
}

static void paint_tasks(MtDraw *d, float x, float y, float w,
                        float h) {
    float top = paint_header(d, x, y, w, "Tasks",
                             "one folder per code in the data "
                             "directory");
    if (g_task_count == 0) {
        paint_message(d, x, top, w,
                      "No tasks yet. Tasks are created through "
                      "the tether server (the task_create tool) "
                      "and live in the data directory's tasks "
                      "folder; a task's brief, its answer, and "
                      "its files are saved together under its "
                      "code.");
        return;
    }
    float list_w = w * 0.36f;
    float view_x = x + list_w + 14.0f;
    float view_w = w - list_w - 14.0f;
    float avail = (y + h) - top;
    int visible = (int)(avail / (ROW_TASK_H + 4.0f));
    if (visible < 1) visible = 1;
    g_task_visible = visible;
    if (g_task_sel < g_task_scroll) g_task_scroll = g_task_sel;
    if (g_task_sel >= g_task_scroll + visible)
        g_task_scroll = g_task_sel - visible + 1;
    if (g_task_scroll < 0) g_task_scroll = 0;
    {
        int max_scroll = g_task_count - visible;
        if (max_scroll < 0) max_scroll = 0;
        if (g_task_scroll > max_scroll) g_task_scroll = max_scroll;
    }
    g_tlist_rx = x; g_tlist_ry = top; g_tlist_rw = list_w;
    g_tlist_rh = avail;

    /* The code list. */
    mt_draw_clip_begin(d, x, top, list_w, avail);
    float ry = top;
    for (int i = g_task_scroll;
         i < g_task_count && ry < y + h; i++, ry += ROW_TASK_H + 4.0f) {
        PanelsTaskSummary *t = &g_tasks[i];
        mt_draw_fill_round_rect(d, x, ry, list_w, ROW_TASK_H, 6.0f,
                                i == g_task_sel ? COL_CARD_SEL
                                                : COL_CARD);
        if (i == g_task_sel)
            mt_draw_stroke_round_rect(d, x, ry, list_w, ROW_TASK_H,
                                      6.0f, COL_ACCENT, 1.0f);
        char line1[96];
        snprintf(line1, sizeof line1, "%s  ·  %s", t->code, t->state);
        mt_draw_text(d, line1, x + 10.0f, ry + 4.0f, list_w - 16.0f,
                     15.0f, 12.5f, COL_TEXT, 1);
        mt_draw_text(d, t->brief, x + 10.0f, ry + 22.0f,
                     list_w - 16.0f, 14.0f, 11.0f, COL_DIM, 0);
        add_hit(x, ry, list_w, ROW_TASK_H, HIT_TASK_ROW, i);
    }
    mt_draw_clip_end(d);
    mt_draw_fill_rect(d, x + list_w + 6.0f, top, 1.0f, avail,
                      COL_BORDER);

    /* The selected task's thread. */
    PanelsTaskSummary *sel = &g_tasks[g_task_sel];
    char head[256];
    snprintf(head, sizeof head, "%s  ·  %s%s%s  ·  %d attachment%s",
             sel->code, sel->state,
             sel->driver[0] ? "  ·  driver: " : "",
             sel->driver[0] ? sel->driver : "",
             sel->attachments, sel->attachments == 1 ? "" : "s");
    mt_draw_text(d, head, view_x, top, view_w, 16.0f, 12.5f,
                 COL_TEXT, 1);
    float thread_top = top + 24.0f;
    float bar_h = 40.0f;
    float thread_h = (y + h - bar_h) - thread_top;
    if (thread_h < 40.0f) thread_h = 40.0f;
    g_thread_rx = view_x; g_thread_ry = thread_top;
    g_thread_rw = view_w; g_thread_rh = thread_h;
    g_thread_view_h = thread_h;

    char buf[1400];
    float total = 0;
    for (int i = 0; i < g_thread_count; i++) {
        task_display(&g_thread[i], buf, sizeof buf);
        total += mt_measure_text(d, buf, view_w - 16.0f, 12.0f, 0) +
                 14.0f;
    }
    g_thread_total = total;
    float max_scroll = total - thread_h;
    if (max_scroll < 0) max_scroll = 0;
    if (g_thread_follow) g_thread_scroll_px = max_scroll;
    if (g_thread_scroll_px > max_scroll)
        g_thread_scroll_px = max_scroll;
    if (g_thread_scroll_px < 0) g_thread_scroll_px = 0;

    mt_draw_clip_begin(d, view_x, thread_top, view_w, thread_h);
    float ey = thread_top - g_thread_scroll_px;
    for (int i = 0; i < g_thread_count; i++) {
        task_display(&g_thread[i], buf, sizeof buf);
        float eh = mt_measure_text(d, buf, view_w - 16.0f, 12.0f, 0) +
                   10.0f;
        if (ey + eh >= thread_top && ey <= thread_top + thread_h) {
            mt_draw_fill_round_rect(d, view_x, ey, view_w, eh, 6.0f,
                                    COL_CARD);
            mt_draw_text(d, buf, view_x + 8.0f, ey + 5.0f,
                         view_w - 16.0f, eh - 6.0f, 12.0f, COL_TEXT,
                         0);
        }
        ey += eh + 4.0f;
    }
    mt_draw_clip_end(d);

    /* The bottom bar: Reply, the one write affordance, or the
     * honest closed state. */
    float by = y + h - 32.0f;
    if (strcmp(sel->state, "closed") == 0) {
        mt_draw_text(d, "This task is closed. It takes no further "
                        "replies.",
                     view_x, by + 6.0f, view_w, 16.0f, 12.0f,
                     COL_DIM, 0);
    } else {
        float btn_w = 96.0f, btn_h = 28.0f;
        float bx = view_x + view_w - btn_w;
        mt_draw_fill_round_rect(d, bx, by, btn_w, btn_h, 7.0f,
                                COL_ACCENT);
        mt_draw_text(d, "Reply", bx + 28.0f, by + 6.0f, btn_w - 8.0f,
                     16.0f, 12.5f, COL_WHITE, 1);
        add_hit(bx, by, btn_w, btn_h, HIT_TASK_REPLY, g_task_sel);
    }
}

void panels_paint(MtDraw *d, float x, float y, float w, float h) {
    if (!d || w <= 0 || h <= 0) return;
    g_hit_count = 0;
    switch (g_view) {
        case PANELS_VIEW_SESSIONS: paint_sessions(d, x, y, w, h); break;
        case PANELS_VIEW_FILES: paint_files(d, x, y, w, h); break;
        case PANELS_VIEW_JOURNAL: paint_journal_like(d, x, y, w, h, 0); break;
        case PANELS_VIEW_ACTIVITY: paint_journal_like(d, x, y, w, h, 1); break;
        case PANELS_VIEW_TASKS: paint_tasks(d, x, y, w, h); break;
    }
}

/* ---------- shared scroll model (see panels.h) ---------- */

#define SCROLL_MIN_THUMB 24.0f
#define SCROLL_NOTCH_PX 54.0f /* the journal wheel step, established */

void panels_scroll_init(PanelsScroll *s) {
    if (!s) return;
    s->offset = 0.0f;
    s->total = 0.0f;
}

float panels_scroll_max(float total, float view_h) {
    float m = total - view_h;
    return m > 0.0f ? m : 0.0f;
}

int panels_scroll_at_bottom(const PanelsScroll *s) {
    return s && s->offset <= 0.5f;
}

void panels_scroll_set_total(PanelsScroll *s, float new_total) {
    if (!s) return;
    if (new_total < 0.0f) new_total = 0.0f;
    if (!panels_scroll_at_bottom(s))
        s->offset += new_total - s->total;
    s->total = new_total;
}

float panels_scroll_clamp(PanelsScroll *s, float view_h) {
    if (!s) return 0.0f;
    float m = panels_scroll_max(s->total, view_h);
    if (s->offset > m) s->offset = m;
    if (s->offset < 0.0f) s->offset = 0.0f;
    return s->offset;
}

void panels_scroll_by(PanelsScroll *s, float delta, float view_h) {
    if (!s) return;
    s->offset += delta;
    panels_scroll_clamp(s, view_h);
}

void panels_scroll_wheel_steps(PanelsScroll *s, float steps,
                               float view_h) {
    panels_scroll_by(s, steps * SCROLL_NOTCH_PX, view_h);
}

void panels_scroll_page(PanelsScroll *s, int dir, float view_h) {
    if (!s || dir == 0) return;
    float step = view_h - 40.0f;
    if (step < 40.0f) step = 40.0f;
    panels_scroll_by(s, dir > 0 ? step : -step, view_h);
}

void panels_scroll_to_bottom(PanelsScroll *s) {
    if (s) s->offset = 0.0f;
}

void panels_scroll_to_top(PanelsScroll *s, float view_h) {
    if (!s) return;
    s->offset = panels_scroll_max(s->total, view_h);
}

static void thumb_size(const PanelsScroll *s, float view_h,
                       float track_h, float *out_h) {
    float h = track_h;
    if (s->total > 0.0f && view_h < s->total)
        h = track_h * view_h / s->total;
    if (h < SCROLL_MIN_THUMB) h = SCROLL_MIN_THUMB;
    if (h > track_h) h = track_h;
    *out_h = h;
}

void panels_scroll_thumb(const PanelsScroll *s, float view_h,
                         float track_y, float track_h,
                         float *out_y, float *out_h) {
    if (!s || !out_y || !out_h) return;
    if (track_h <= 0.0f) {
        *out_y = track_y;
        *out_h = 0.0f;
        return;
    }
    float th;
    thumb_size(s, view_h, track_h, &th);
    float m = panels_scroll_max(s->total, view_h);
    float off = s->offset;
    if (off > m) off = m;
    if (off < 0.0f) off = 0.0f;
    float travel = track_h - th;
    float frac_from_top = (m > 0.0f) ? (m - off) / m : 0.0f;
    *out_y = track_y + frac_from_top * travel;
    *out_h = th;
}

float panels_scroll_offset_for_thumb_y(const PanelsScroll *s,
                                       float view_h, float track_y,
                                       float track_h, float thumb_y) {
    if (!s) return 0.0f;
    float m = panels_scroll_max(s->total, view_h);
    if (m <= 0.0f || track_h <= 0.0f) return 0.0f;
    float th;
    thumb_size(s, view_h, track_h, &th);
    float travel = track_h - th;
    if (travel <= 0.0f) return 0.0f;
    float frac = (thumb_y - track_y) / travel;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    return (1.0f - frac) * m;
}

/* Top-anchored lists (the rail's TOOLS list, Defect 3): the model
 * is bottom-anchored, so a top-anchored list is drawn shifted up
 * by this many pixels from its natural top. offset = max (the
 * model's "fully scrolled up") is the list's home: shift 0, the
 * first row at the top. offset = 0 shows the tail: the last rows.
 * The scrollbar geometry above already reads the same way (the
 * thumb sits at the track top exactly when shift is 0), so no
 * second translation is needed there. */
float panels_scroll_top_shift(const PanelsScroll *s, float view_h) {
    if (!s) return 0.0f;
    float m = panels_scroll_max(s->total, view_h);
    float off = s->offset;
    if (off > m) off = m;
    if (off < 0.0f) off = 0.0f;
    return m - off;
}

/* The rect-liveness rule for a scrolled row: 1 when the row's
 * [row_y, row_y + row_h] intersects the viewport's
 * [view_top, view_top + view_h]. A row outside keeps no live
 * click rect, the same discipline the Chat stack's Permission
 * cards follow. */
int panels_scroll_row_visible(float row_y, float row_h,
                              float view_top, float view_h) {
    return (row_y + row_h > view_top && row_y < view_top + view_h)
               ? 1
               : 0;
}

/* ---------- events ---------- */

int panels_click(float mx, float my, PanelsAction *out) {
    if (out) {
        out->kind = PANELS_ACTION_NONE;
        out->session_id[0] = '\0';
        out->task_code[0] = '\0';
    }
    for (int i = g_hit_count - 1; i >= 0; i--) {
        Hit *hit = &g_hits[i];
        if (mx < hit->x || mx >= hit->x + hit->w || my < hit->y ||
            my >= hit->y + hit->h)
            continue;
        if (hit->kind == HIT_NEW_SESSION) {
            if (out) out->kind = PANELS_ACTION_NEW_SESSION;
            return 1;
        }
        if (hit->kind == HIT_SESSION_ROW) {
            g_sess_sel = hit->index;
            if (out) {
                out->kind = PANELS_ACTION_LOAD_SESSION;
                copy_str(out->session_id, sizeof out->session_id,
                         g_sessions[hit->index].id);
            }
            return 1;
        }
        if (hit->kind == HIT_TASK_ROW) {
            select_task(hit->index);
            return 1;
        }
        if (hit->kind == HIT_TASK_REPLY) {
            if (out && hit->index >= 0 && hit->index < g_task_count) {
                out->kind = PANELS_ACTION_TASK_REPLY;
                copy_str(out->task_code, sizeof out->task_code,
                         g_tasks[hit->index].code);
            }
            return 1;
        }
        if (hit->kind == HIT_FILE_ROW) {
            /* Find the visible position for selection bookkeeping. */
            for (int vi = 0; vi < g_vis_count; vi++)
                if (g_vis[vi] == hit->index) g_file_sel = vi;
            FileEntry *e = &g_files[hit->index];
            if (e->is_dir) {
                e->collapsed = !e->collapsed;
                compute_visible();
            } else {
                open_file(hit->index);
            }
            return 1;
        }
    }
    return 0;
}

static void thread_scroll_by(float delta) {
    g_thread_scroll_px += delta;
    if (g_thread_scroll_px < 0) g_thread_scroll_px = 0;
    float max_scroll = g_thread_total - g_thread_view_h;
    if (max_scroll < 0) max_scroll = 0;
    if (g_thread_scroll_px > max_scroll)
        g_thread_scroll_px = max_scroll;
    g_thread_follow = (g_thread_scroll_px >= max_scroll - 1.0f);
}

static void tasks_wheel(int steps, int to_list) {
    if (to_list) {
        int max_scroll = g_task_count - g_task_visible;
        if (max_scroll < 0) max_scroll = 0;
        g_task_scroll -= steps * 3;
        if (g_task_scroll < 0) g_task_scroll = 0;
        if (g_task_scroll > max_scroll) g_task_scroll = max_scroll;
    } else {
        thread_scroll_by(-(float)steps * 54.0f);
    }
}

static void journal_scroll_by(float delta) {
    PanelsView v = g_view;
    g_jscroll[v] += delta;
    if (g_jscroll[v] < 0) g_jscroll[v] = 0;
    float max_scroll = g_jtotal - g_jview_h;
    if (max_scroll < 0) max_scroll = 0;
    if (g_jscroll[v] > max_scroll) g_jscroll[v] = max_scroll;
    g_jfollow[v] = (g_jscroll[v] >= max_scroll - 1.0f);
}

static void files_wheel(int steps, int to_viewer) {
    if (to_viewer) {
        g_view_scroll -= steps * 3;
        if (g_view_scroll < 0) g_view_scroll = 0;
        if (g_view_scroll > view_max_scroll())
            g_view_scroll = view_max_scroll();
    } else {
        int max_scroll = g_vis_count - g_file_visible;
        if (max_scroll < 0) max_scroll = 0;
        g_file_scroll -= steps * 3;
        if (g_file_scroll < 0) g_file_scroll = 0;
        if (g_file_scroll > max_scroll) g_file_scroll = max_scroll;
    }
}

void panels_wheel(int steps) {
    float delta = -(float)steps * 54.0f;
    switch (g_view) {
        case PANELS_VIEW_SESSIONS: {
            int max_scroll = g_session_count - g_sess_visible;
            if (max_scroll < 0) max_scroll = 0;
            g_sess_scroll -= steps * 3;
            if (g_sess_scroll < 0) g_sess_scroll = 0;
            if (g_sess_scroll > max_scroll) g_sess_scroll = max_scroll;
            break;
        }
        case PANELS_VIEW_FILES:
            files_wheel(steps,
                        g_open_loaded && g_open_result == PANELS_FILE_OK);
            break;
        case PANELS_VIEW_JOURNAL:
        case PANELS_VIEW_ACTIVITY:
            journal_scroll_by(delta);
            break;
        case PANELS_VIEW_TASKS:
            tasks_wheel(steps, 0);
            break;
    }
}

void panels_wheel_at(float mx, float my, int steps) {
    /* Files has two scrollable sub-areas side by side. Before this
     * routing existed, opening a file captured the wheel for the
     * viewer and a long tree beside it could not be wheeled at all
     * (its rows were reachable only by keyboard selection). */
    if (g_view == PANELS_VIEW_TASKS && g_task_count > 0) {
        if (mx >= g_tlist_rx && mx < g_tlist_rx + g_tlist_rw &&
            my >= g_tlist_ry && my < g_tlist_ry + g_tlist_rh) {
            tasks_wheel(steps, 1);
            return;
        }
        if (mx >= g_thread_rx && mx < g_thread_rx + g_thread_rw &&
            my >= g_thread_ry && my < g_thread_ry + g_thread_rh) {
            tasks_wheel(steps, 0);
            return;
        }
    }
    if (g_view == PANELS_VIEW_FILES && g_open_loaded &&
        g_open_result == PANELS_FILE_OK) {
        if (mx >= g_list_rx && mx < g_list_rx + g_list_rw &&
            my >= g_list_ry && my < g_list_ry + g_list_rh) {
            files_wheel(steps, 0);
            return;
        }
        if (mx >= g_view_rx && mx < g_view_rx + g_view_rw &&
            my >= g_view_ry && my < g_view_ry + g_view_rh) {
            files_wheel(steps, 1);
            return;
        }
    }
    panels_wheel(steps);
}

int panels_key(int key, PanelsAction *out) {
    if (out) {
        out->kind = PANELS_ACTION_NONE;
        out->session_id[0] = '\0';
        out->task_code[0] = '\0';
    }
    if (key == PANELS_KEY_REFRESH) {
        panels_refresh();
        return 1;
    }
    switch (g_view) {
        case PANELS_VIEW_SESSIONS:
            if (key == PANELS_KEY_UP && g_sess_sel > 0) { g_sess_sel--; return 1; }
            if (key == PANELS_KEY_DOWN && g_sess_sel < g_session_count - 1) { g_sess_sel++; return 1; }
            if (key == PANELS_KEY_PAGE_UP) {
                g_sess_sel -= g_sess_visible;
                if (g_sess_sel < 0) g_sess_sel = 0;
                return 1;
            }
            if (key == PANELS_KEY_PAGE_DOWN) {
                g_sess_sel += g_sess_visible;
                if (g_sess_sel > g_session_count - 1) g_sess_sel = g_session_count - 1;
                if (g_sess_sel < 0) g_sess_sel = 0;
                return 1;
            }
            if (key == PANELS_KEY_HOME) { g_sess_sel = 0; return 1; }
            if (key == PANELS_KEY_END) {
                g_sess_sel = g_session_count > 0 ? g_session_count - 1 : 0;
                return 1;
            }
            if (key == PANELS_KEY_ENTER && g_session_count > 0 && out) {
                out->kind = PANELS_ACTION_LOAD_SESSION;
                copy_str(out->session_id, sizeof out->session_id,
                         g_sessions[g_sess_sel].id);
                return 1;
            }
            return 0;
        case PANELS_VIEW_FILES:
            if (key == PANELS_KEY_UP && g_file_sel > 0) { g_file_sel--; return 1; }
            if (key == PANELS_KEY_DOWN && g_file_sel < g_vis_count - 1) { g_file_sel++; return 1; }
            if (key == PANELS_KEY_PAGE_UP) {
                if (g_open_loaded && g_open_result == PANELS_FILE_OK) {
                    g_view_scroll -= g_view_visible;
                    if (g_view_scroll < 0) g_view_scroll = 0;
                } else {
                    g_file_sel -= g_file_visible;
                    if (g_file_sel < 0) g_file_sel = 0;
                }
                return 1;
            }
            if (key == PANELS_KEY_PAGE_DOWN) {
                if (g_open_loaded && g_open_result == PANELS_FILE_OK) {
                    g_view_scroll += g_view_visible;
                    if (g_view_scroll > view_max_scroll())
                        g_view_scroll = view_max_scroll();
                } else {
                    g_file_sel += g_file_visible;
                    if (g_file_sel > g_vis_count - 1) g_file_sel = g_vis_count - 1;
                    if (g_file_sel < 0) g_file_sel = 0;
                }
                return 1;
            }
            if (key == PANELS_KEY_HOME) { g_file_sel = 0; g_view_scroll = 0; return 1; }
            if (key == PANELS_KEY_END) {
                g_file_sel = g_vis_count > 0 ? g_vis_count - 1 : 0;
                return 1;
            }
            if (key == PANELS_KEY_ENTER && g_vis_count > 0) {
                int ei = g_vis[g_file_sel];
                if (g_files[ei].is_dir) {
                    g_files[ei].collapsed = !g_files[ei].collapsed;
                    compute_visible();
                } else {
                    open_file(ei);
                }
                return 1;
            }
            return 0;
        case PANELS_VIEW_TASKS:
            if (key == PANELS_KEY_UP && g_task_sel > 0) {
                select_task(g_task_sel - 1);
                return 1;
            }
            if (key == PANELS_KEY_DOWN &&
                g_task_sel < g_task_count - 1) {
                select_task(g_task_sel + 1);
                return 1;
            }
            if (key == PANELS_KEY_PAGE_UP) {
                thread_scroll_by(-g_thread_view_h);
                return 1;
            }
            if (key == PANELS_KEY_PAGE_DOWN) {
                thread_scroll_by(g_thread_view_h);
                return 1;
            }
            if (key == PANELS_KEY_HOME) {
                select_task(0);
                return 1;
            }
            if (key == PANELS_KEY_END) {
                select_task(g_task_count - 1);
                return 1;
            }
            if (key == PANELS_KEY_ENTER && g_task_count > 0 && out &&
                strcmp(g_tasks[g_task_sel].state, "closed") != 0) {
                out->kind = PANELS_ACTION_TASK_REPLY;
                copy_str(out->task_code, sizeof out->task_code,
                         g_tasks[g_task_sel].code);
                return 1;
            }
            return 0;
        case PANELS_VIEW_JOURNAL:
        case PANELS_VIEW_ACTIVITY:
            if (key == PANELS_KEY_UP) { journal_scroll_by(-54.0f); return 1; }
            if (key == PANELS_KEY_DOWN) { journal_scroll_by(54.0f); return 1; }
            if (key == PANELS_KEY_PAGE_UP) { journal_scroll_by(-g_jview_h); return 1; }
            if (key == PANELS_KEY_PAGE_DOWN) { journal_scroll_by(g_jview_h); return 1; }
            if (key == PANELS_KEY_HOME) {
                g_jscroll[g_view] = 0;
                g_jfollow[g_view] = 0;
                return 1;
            }
            if (key == PANELS_KEY_END) {
                g_jfollow[g_view] = 1;
                return 1;
            }
            return 0;
    }
    return 0;
}
