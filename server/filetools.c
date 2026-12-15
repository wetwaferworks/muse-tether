/* filetools.c - see filetools.h and docs/PHASE2.md section 3.
 *
 * Order of operations for every file tool (section 3.1): confine
 * first, gate second, then act. A confinement refusal is a plain
 * error in the result; the dispatch layer journals the call like
 * every other. File contents are never journaled: summaries carry
 * the canonical path, and for write_file the byte count. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L /* strdup, dirent under -std=c17 */
#endif
#include "filetools.h"
#include "sha256.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <fcntl.h>
#endif

#define READ_CAP (1024 * 1024)      /* read_file: 1 MiB */
#define LIST_CAP 500                /* list_dir: entries shown */
#define BUILD_OUT_CAP (256 * 1024)  /* run_build: output kept */

/* Confine args' "path" into canon. On failure the refusal text is
 * in out and 0 is returned. The two refusals are distinct on
 * purpose: no roots configured is an owner setup matter, outside
 * the roots is a confinement matter. */
static int confine_or_explain(TetherConfig *cfg, const Json *args,
                              const char *tool, StrBuf *out,
                              char *canon, size_t canon_len,
                              char *summary, size_t summary_len) {
    const char *path = json_get_string(args, "path", NULL);
    if (!path || !*path) {
        sb_printf(out, "%s: missing required argument 'path'.", tool);
        return 0;
    }
    if (summary) tether_oneline(summary, summary_len, path, 160);
    if (cfg->file_root_count == 0) {
        sb_printf(out,
                  "%s: no file roots are configured on this machine, so the "
                  "file tools refuse every call. The owner can add file_root "
                  "lines to tether.conf in the Muse Tether data directory.",
                  tool);
        return 0;
    }
    if (!tether_confine_path(cfg, path, canon, canon_len)) {
        sb_printf(out,
                  "%s: '%s' is outside the configured file roots. The file "
                  "tools may only touch paths inside a file_root from "
                  "tether.conf.", tool, path);
        return 0;
    }
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    return 1;
}

/* Run the generalized gate for a subject. On refusal the standard
 * permission text is in out and 0 is returned. */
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

/* ---------------- list_dir ---------------- */

typedef struct {
    char *name;
    int kind; /* 0 dir, 1 file, 2 other */
    long long size;
} DirEntry;

static int entry_cmp(const void *a, const void *b) {
    return strcmp(((const DirEntry *)a)->name, ((const DirEntry *)b)->name);
}

int tether_tool_list_dir(TetherConfig *cfg, const char *origin,
                         const Json *args, StrBuf *out,
                         char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "list_dir", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "list_dir %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    DirEntry *entries = NULL;
    size_t count = 0, cap = 0;
    int failed = 0;
#ifdef _WIN32
    char pattern[TETHER_PATH_MAX + 4];
    snprintf(pattern, sizeof pattern, "%s\\*", canon);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        sb_printf(out, "list_dir: '%s' is not a readable directory.", canon);
        return 1;
    }
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 64;
            DirEntry *next = (DirEntry *)realloc(entries, ncap * sizeof *next);
            if (!next) { failed = 1; break; }
            entries = next;
            cap = ncap;
        }
        entries[count].name = _strdup(fd.cFileName);
        if (!entries[count].name) { failed = 1; break; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            entries[count].kind = 0;
            entries[count].size = 0;
        } else {
            entries[count].kind = 1;
            entries[count].size =
                ((long long)fd.nFileSizeHigh << 32) | (long long)fd.nFileSizeLow;
        }
        count++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(canon);
    if (!d) {
        sb_printf(out, "list_dir: '%s' is not a readable directory.", canon);
        return 1;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char child[TETHER_PATH_MAX + 512];
        if (snprintf(child, sizeof child, "%s/%s", canon, de->d_name)
                >= (int)sizeof child)
            continue;
        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 64;
            DirEntry *next = (DirEntry *)realloc(entries, ncap * sizeof *next);
            if (!next) { failed = 1; break; }
            entries = next;
            cap = ncap;
        }
        entries[count].name = strdup(de->d_name);
        if (!entries[count].name) { failed = 1; break; }
        if (S_ISDIR(st.st_mode)) {
            entries[count].kind = 0;
            entries[count].size = 0;
        } else if (S_ISREG(st.st_mode)) {
            entries[count].kind = 1;
            entries[count].size = (long long)st.st_size;
        } else {
            entries[count].kind = 2;
            entries[count].size = 0;
        }
        count++;
    }
    closedir(d);
#endif
    if (failed) {
        for (size_t i = 0; i < count; i++) free(entries[i].name);
        free(entries);
        sb_puts(out, "list_dir: out of memory.");
        return 1;
    }
    if (count > 1) qsort(entries, count, sizeof *entries, entry_cmp);
    size_t shown = count < LIST_CAP ? count : LIST_CAP;
    sb_printf(out, "path: %s\nentries: %zu", canon, count);
    if (count > shown) sb_printf(out, " (showing first %zu)", shown);
    sb_putc(out, '\n');
    for (size_t i = 0; i < shown; i++) {
        if (entries[i].kind == 0)
            sb_printf(out, "dir\t%s\n", entries[i].name);
        else if (entries[i].kind == 1)
            sb_printf(out, "file\t%lld\t%s\n", entries[i].size, entries[i].name);
        else
            sb_printf(out, "other\t%s\n", entries[i].name);
    }
    if (count > shown)
        sb_puts(out, "[listing capped at 500 entries]\n");
    for (size_t i = 0; i < count; i++) free(entries[i].name);
    free(entries);
    return 0;
}

/* ---------------- read_file ---------------- */

int tether_tool_read_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "read_file", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "read_file %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(canon);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        sb_printf(out, "read_file: '%s' is not a readable file.", canon);
        return 1;
    }
#else
    struct stat st;
    if (stat(canon, &st) != 0 || !S_ISREG(st.st_mode)) {
        sb_printf(out, "read_file: '%s' is not a readable file.", canon);
        return 1;
    }
    if (st.st_size > READ_CAP) {
        sb_printf(out,
                  "read_file: '%s' is %lld bytes, over the 1 MiB text cap. "
                  "Refusing rather than returning a partial file.",
                  canon, (long long)st.st_size);
        return 1;
    }
#endif
    FILE *f = fopen(canon, "rb");
    if (!f) {
        sb_printf(out, "read_file: '%s' could not be opened.", canon);
        return 1;
    }
    char *buf = (char *)malloc(READ_CAP + 1);
    if (!buf) {
        fclose(f);
        sb_puts(out, "read_file: out of memory.");
        return 1;
    }
    size_t got = fread(buf, 1, READ_CAP + 1, f);
    fclose(f);
    if (got > READ_CAP) {
        free(buf);
        sb_printf(out,
                  "read_file: '%s' is over the 1 MiB text cap. Refusing "
                  "rather than returning a partial file.", canon);
        return 1;
    }
    if (memchr(buf, '\0', got) != NULL) {
        free(buf);
        sb_printf(out,
                  "read_file: '%s' is %zu bytes and appears to be binary "
                  "(it contains a NUL byte). read_file returns text only; "
                  "binary carriage is not supported.", canon, got);
        return 1;
    }
    sb_putn(out, buf, got);
    free(buf);
    return 0;
}

/* ---------------- write_file ---------------- */

int tether_tool_write_file(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    const char *content = json_get_string(args, "content", NULL);
    if (!content) {
        sb_puts(out, "write_file: missing required argument 'content'.");
        return 1;
    }
    size_t nbytes = strlen(content);
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "write_file", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    char subject[TETHER_PATH_MAX + 64];
    snprintf(subject, sizeof subject, "write_file %s (%zu bytes)",
             canon, nbytes);
    if (summary)
        snprintf(summary, summary_len, "%s (%zu bytes)", canon, nbytes);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    /* Write to a temporary sibling and rename over the target, so
     * a crash never leaves a torn file (docs/PHASE2.md 3.1). */
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    char tmp[TETHER_PATH_MAX + 64];
    if (snprintf(tmp, sizeof tmp, "%s.tether-tmp", canon) >= (int)sizeof tmp) {
        sb_puts(out, "write_file: path too long.");
        return 1;
    }
    (void)sep;
#ifdef _WIN32
    /* A planted reparse point (link) at the staging path must
     * fail the write, never redirect it outside the roots: the
     * target path is confined, but CREATE_ALWAYS would follow a
     * link at the staging sibling (code review 2026-12-13,
     * Finding 3). */
    DWORD tmp_attrs = GetFileAttributesA(tmp);
    if (tmp_attrs != INVALID_FILE_ATTRIBUTES &&
        (tmp_attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        sb_printf(out, "write_file: the staging file beside '%s' is a "
                       "link (reparse point); refusing to follow it, "
                       "since it could point outside the file roots. "
                       "Remove the link and retry.", canon);
        return 1;
    }
    HANDLE h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        sb_printf(out, "write_file: could not create a temporary file "
                       "beside '%s' (the parent directory must exist and "
                       "be inside a root).", canon);
        return 1;
    }
    size_t off = 0;
    int ok = 1;
    while (off < nbytes) {
        DWORD want = (DWORD)((nbytes - off) > (1u << 30)
                                 ? (1u << 30) : (nbytes - off));
        DWORD wrote = 0;
        if (!WriteFile(h, content + off, want, &wrote, NULL) || wrote == 0) {
            ok = 0;
            break;
        }
        off += wrote;
    }
    CloseHandle(h);
    if (!ok || !MoveFileExA(tmp, canon,
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(tmp);
        sb_printf(out, "write_file: failed writing '%s'.", canon);
        return 1;
    }
#else
    /* O_NOFOLLOW: a planted symlink at the staging path fails
     * the write (ELOOP) instead of redirecting it outside the
     * roots... confinement checks the target path, and this
     * sibling open is part of the write path (code review
     * 2026-12-13, Finding 3). O_NONBLOCK keeps a planted FIFO
     * from hanging the open, and the fstat check then refuses
     * anything that is not a regular file. */
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW |
                       O_NONBLOCK, 0600);
    if (fd < 0) {
        if (errno == ELOOP) {
            sb_printf(out, "write_file: the staging file beside '%s' is "
                           "a symbolic link; refusing to follow it, "
                           "since it could point outside the file "
                           "roots. Remove the link and retry.", canon);
        } else {
            sb_printf(out, "write_file: could not create a temporary file "
                           "beside '%s' (the parent directory must exist and "
                           "be inside a root).", canon);
        }
        return 1;
    }
    struct stat staging_st;
    if (fstat(fd, &staging_st) != 0 || !S_ISREG(staging_st.st_mode)) {
        close(fd);
        unlink(tmp);
        sb_printf(out, "write_file: the staging path beside '%s' is not "
                       "a regular file; refusing to write through it.",
                  canon);
        return 1;
    }
    size_t off = 0;
    int ok = 1;
    while (off < nbytes) {
        ssize_t w = write(fd, content + off, nbytes - off);
        if (w <= 0) { ok = 0; break; }
        off += (size_t)w;
    }
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(tmp, canon) != 0) {
        unlink(tmp);
        sb_printf(out, "write_file: failed writing '%s'.", canon);
        return 1;
    }
#endif
    sb_printf(out, "write_file: wrote %zu bytes to %s", nbytes, canon);
    return 0;
}

/* ---------------- run_build ---------------- */

int tether_tool_run_build(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    const char *name = json_get_string(args, "name", NULL);
    if (!name || !*name) {
        sb_puts(out, "run_build: missing required argument 'name'.");
        return 1;
    }
    if (summary)
        snprintf(summary, summary_len, "run_build %s", name);
    const TetherBuildCmd *build = NULL;
    for (int i = 0; i < cfg->build_count; i++) {
        if (strcmp(cfg->builds[i].name, name) == 0) {
            build = &cfg->builds[i];
            break;
        }
    }
    if (!build) {
        if (cfg->build_count == 0) {
            sb_printf(out,
                      "run_build: no builds are configured on this machine. "
                      "The owner defines them as build.<name>=<command line> "
                      "in tether.conf. '%s' is not defined.", name);
        } else {
            sb_printf(out, "run_build: '%s' is not a defined build. "
                           "Defined builds:", name);
            for (int i = 0; i < cfg->build_count; i++)
                sb_printf(out, " %s", cfg->builds[i].name);
            sb_putc(out, '.');
        }
        return 1;
    }
    char subject[TETHER_BUILD_NAME_MAX + 32];
    snprintf(subject, sizeof subject, "run_build %s", name);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    double tms = json_get_number(args, "timeout_ms", 300000);
    if (tms < 1000) tms = 1000;
    if (tms > 600000) tms = 600000;
    char *buf = (char *)malloc(BUILD_OUT_CAP + 1);
    if (!buf) {
        sb_puts(out, "run_build: out of memory.");
        return 1;
    }
    int truncated = 0;
    int code = tether_run_shell(build->command, (int)tms, buf,
                                BUILD_OUT_CAP + 1, &truncated);
    if (code == -1) {
        sb_printf(out, "run_build: build '%s' failed to start.", name);
        free(buf);
        return 1;
    }
    if (code == -2) {
        sb_printf(out, "run_build: build '%s' timed out after %d ms\n"
                       "--- output ---\n%s", name, (int)tms, buf);
        free(buf);
        return 1;
    }
    sb_printf(out, "exit_code: %d\n--- output ---\n%s", code, buf);
    if (truncated) sb_puts(out, "\n[output truncated at 256 KiB]");
    free(buf);
    return code != 0;
}

/* ---------------- file senses (Operator's Toolkit wave) --------
 *
 * The eight tools below share the Phase 2 discipline: confine
 * first, gate second, then act. Tree walks never follow a
 * symlinked (reparse-point) directory, and search_files
 * re-confines every file before reading it, so a link planted
 * inside the roots cannot carry a read outside them. Every
 * result is hard-capped; when a cap cuts a result the output
 * says so and names the cap. There is no delete here: the only
 * removals are this suite's own staging siblings (the write_file
 * discipline) and move_file's cross-volume fallback removing
 * the original after its copy verifies, which is the second
 * half of the move itself. */

#define SEARCH_FILES_CAP 2000       /* search: files scanned */
#define SEARCH_VISIT_CAP 10000      /* search: entries visited */
#define SEARCH_HITS_CAP 100         /* search: hits returned */
#define SEARCH_EXCERPT_CAP 160      /* search: chars per excerpt */
#define SEARCH_FILE_CAP (1024 * 1024) /* search: per-file scan cap */
#define FIND_VISIT_CAP 20000        /* find: entries visited */
#define FIND_HITS_CAP 500           /* find: matches returned */
#define WALK_DEPTH_CAP 32           /* both walks: depth */
#define TAIL_LINES_MAX 500          /* tail: lines per call */
#define TAIL_LINE_CAP 2048          /* tail: chars shown per line */
#define COPY_CHUNK (64 * 1024)      /* copy/hash streaming chunk */

static int json_get_bool(const Json *args, const char *key, int fallback) {
    const Json *v = json_get(args, key);
    if (v && v->type == JSON_BOOL) return v->boolean;
    return fallback;
}

/* Confine the path in args[key]. Same two refusals as
 * confine_or_explain, worded for a named argument. */
static int confine_named_or_explain(TetherConfig *cfg, const Json *args,
                                    const char *key, const char *tool,
                                    StrBuf *out,
                                    char *canon, size_t canon_len) {
    const char *path = json_get_string(args, key, NULL);
    if (!path || !*path) {
        sb_printf(out, "%s: missing required argument '%s'.", tool, key);
        return 0;
    }
    if (cfg->file_root_count == 0) {
        sb_printf(out,
                  "%s: no file roots are configured on this machine, so the "
                  "file tools refuse every call. The owner can add file_root "
                  "lines to tether.conf in the Muse Tether data directory.",
                  tool);
        return 0;
    }
    if (!tether_confine_path(cfg, path, canon, canon_len)) {
        sb_printf(out,
                  "%s: '%s' (argument '%s') is outside the configured file "
                  "roots. The file tools may only touch paths inside a "
                  "file_root from tether.conf.", tool, path, key);
        return 0;
    }
    return 1;
}

/* One stat for both platforms. lstat semantics: a symlink is
 * reported as a link, never as its target. */
typedef struct {
    int exists;
    int is_dir;
    int is_reg;
    int is_link;
    long long size;
    long long mtime; /* epoch seconds */
} FsInfo;

static void fs_info(const char *path, FsInfo *fi) {
    memset(fi, 0, sizeof *fi);
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return;
    fi->exists = 1;
    fi->is_link = (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    fi->is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    fi->is_reg = !fi->is_dir && !fi->is_link;
    fi->size = ((long long)fad.nFileSizeHigh << 32) |
               (long long)fad.nFileSizeLow;
    ULARGE_INTEGER t;
    t.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    t.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    fi->mtime = (long long)((t.QuadPart - 116444736000000000ULL) /
                            10000000ULL);
#else
    struct stat st;
    if (lstat(path, &st) != 0) return;
    fi->exists = 1;
    fi->is_link = S_ISLNK(st.st_mode);
    fi->is_dir = S_ISDIR(st.st_mode);
    fi->is_reg = S_ISREG(st.st_mode);
    fi->size = (long long)st.st_size;
    fi->mtime = (long long)st.st_mtime;
#endif
}

static void format_utc(long long epoch, char *buf, size_t len) {
    time_t t = (time_t)epoch;
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    if (len && strftime(buf, len, "%Y-%m-%d %H:%M:%S UTC", &tmv) == 0)
        snprintf(buf, len, "(unknown)");
}

/* ---------------- glob + substring (pure, unit-tested) ---------------- */

static int ch_eq(char a, char b, int ci) {
    if (ci)
        return tolower((unsigned char)a) == tolower((unsigned char)b);
    return a == b;
}

int tether_glob_match(const char *pattern, const char *text,
                      int full, int ci) {
    if (!pattern || !text) return 0;
    const char *star_p = NULL, *star_t = NULL;
    const char *p = pattern, *t = text;
    while (*t) {
        if (*p == '*') {
            star_p = ++p;
            star_t = t;
        } else if (*p == '?' || (*p && ch_eq(*p, *t, ci))) {
            p++;
            t++;
        } else if (*p == '\0' && !full) {
            return 1; /* prefix mode: the pattern matched */
        } else if (star_p) {
            /* Includes the full-mode *p == '\0' case: the star
             * may still have text to give back so the pattern's
             * tail can land exactly on the end. */
            p = star_p;
            t = ++star_t;
        } else {
            return 0;
        }
    }
    while (*p == '*') p++;
    return *p == '\0';
}

int tether_text_contains(const char *haystack, const char *needle,
                         int ci) {
    if (!haystack || !needle || !*needle) return 0;
    if (!ci) return strstr(haystack, needle) != NULL;
    size_t nl = strlen(needle);
    for (const char *s = haystack; *s; s++) {
        size_t i = 0;
        while (i < nl && s[i] && ch_eq(s[i], needle[i], 1)) i++;
        if (i == nl) return 1;
    }
    return 0;
}

static int line_matches(const char *line, const char *query,
                        int glob, int ci) {
    if (!glob) return tether_text_contains(line, query, ci);
    /* A glob search hits when the pattern matches starting at
     * some offset in the line (prefix-anchored at that offset). */
    for (const char *s = line;; s++) {
        if (tether_glob_match(query, s, 0, ci)) return 1;
        if (*s == '\0') return 0;
    }
}

/* ---------------- bounded tree walk ----------------
 * Visits entries under a confined directory. Symlinked
 * directories are reported but never descended into, so the
 * walk cannot loop or leave the roots through a link. */

typedef struct {
    int visited;
    int visit_cap;
    int capped; /* the visit cap stopped the walk */
    int stop;   /* the callback asked to stop (a result cap) */
} WalkState;

typedef void (*WalkFn)(const char *path, const char *name,
                       const FsInfo *info, void *ctx);

static void walk_rec(WalkState *ws, const char *dir, int depth,
                     WalkFn fn, void *ctx) {
    if (depth > WALK_DEPTH_CAP || ws->capped || ws->stop) return;
#ifdef _WIN32
    const char sep = '\\';
    char pattern[TETHER_PATH_MAX + 4];
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 ||
            strcmp(fd.cFileName, "..") == 0)
            continue;
        if (ws->visited >= ws->visit_cap) { ws->capped = 1; break; }
        ws->visited++;
        char child[TETHER_PATH_MAX + 512];
        if (snprintf(child, sizeof child, "%s%c%s", dir, sep,
                     fd.cFileName) >= (int)sizeof child)
            continue;
        FsInfo fi;
        fi.exists = 1;
        fi.is_link =
            (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        fi.is_dir =
            (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        fi.is_reg = !fi.is_dir && !fi.is_link;
        fi.size = ((long long)fd.nFileSizeHigh << 32) |
                  (long long)fd.nFileSizeLow;
        fi.mtime = 0;
        fn(child, fd.cFileName, &fi, ctx);
        if (fi.is_dir && !fi.is_link)
            walk_rec(ws, child, depth + 1, fn, ctx);
    } while (!ws->capped && !ws->stop && FindNextFileA(h, &fd));
    FindClose(h);
#else
    const char sep = '/';
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (ws->visited >= ws->visit_cap) { ws->capped = 1; break; }
        if (ws->stop) break;
        ws->visited++;
        char child[TETHER_PATH_MAX + 512];
        if (snprintf(child, sizeof child, "%s%c%s", dir, sep,
                     de->d_name) >= (int)sizeof child)
            continue;
        FsInfo fi;
        fs_info(child, &fi);
        if (!fi.exists) continue;
        fn(child, de->d_name, &fi, ctx);
        if (fi.is_dir && !fi.is_link)
            walk_rec(ws, child, depth + 1, fn, ctx);
    }
    closedir(d);
#endif
    (void)sep;
}

/* ---------------- search_files ---------------- */

typedef struct {
    TetherConfig *cfg;
    WalkState *ws;
    StrBuf *out;
    const char *query;
    int glob, ci;
    int files_scanned, hits, files_with_hits;
    int skipped_binary, skipped_oversize, skipped_escape;
    int skipped_unreadable;
} SearchCtx;

static void search_cb(const char *path, const char *name,
                      const FsInfo *fi, void *vctx) {
    SearchCtx *c = (SearchCtx *)vctx;
    (void)name;
    if (!fi->is_reg) return;
    if (c->files_scanned >= SEARCH_FILES_CAP) {
        c->ws->stop = 1;
        return;
    }
    if (fi->size > SEARCH_FILE_CAP) {
        c->skipped_oversize++;
        return;
    }
    /* The walk starts inside the roots, but a file here can be a
     * link whose target is outside them: re-confine before any
     * read, so the target's bytes never cross. */
    char canon[TETHER_PATH_MAX];
    if (!tether_confine_path(c->cfg, path, canon, sizeof canon)) {
        c->skipped_escape++;
        return;
    }
    FILE *f = fopen(canon, "rb");
    if (!f) {
        c->skipped_unreadable++;
        return;
    }
    char *buf = (char *)malloc(SEARCH_FILE_CAP + 1);
    if (!buf) {
        fclose(f);
        c->skipped_unreadable++;
        return;
    }
    size_t got = fread(buf, 1, SEARCH_FILE_CAP + 1, f);
    fclose(f);
    c->files_scanned++;
    if (memchr(buf, '\0', got) != NULL) {
        c->skipped_binary++;
        free(buf);
        return;
    }
    buf[got] = '\0';
    int file_hit = 0;
    long lineno = 0;
    char *p = buf;
    char *buf_end = buf + got;
    /* Lines are bounded by the buffer end. (An earlier version
     * tested the byte before the cursor for '\n' to detect the
     * end, but the previous pass had already overwritten that
     * '\n' with '\0', so the guard never fired: every file got
     * a phantom final empty line, and an empty file a phantom
     * line 1, which glob patterns that match "" turned into
     * phantom hits with invented line numbers.) */
    while (p < buf_end) {
        char *nl = memchr(p, '\n', (size_t)(buf_end - p));
        if (nl) *nl = '\0';
        lineno++;
        size_t ll = strlen(p);
        if (ll && p[ll - 1] == '\r') p[ll - 1] = '\0';
        if (line_matches(p, c->query, c->glob, c->ci)) {
            c->hits++;
            if (!file_hit) {
                file_hit = 1;
                c->files_with_hits++;
            }
            if (strlen(p) > SEARCH_EXCERPT_CAP)
                sb_printf(c->out, "%s:%ld: %.*s...\n", canon, lineno,
                          SEARCH_EXCERPT_CAP, p);
            else
                sb_printf(c->out, "%s:%ld: %s\n", canon, lineno, p);
            if (c->hits >= SEARCH_HITS_CAP) {
                c->ws->stop = 1;
                free(buf);
                return;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(buf);
}

int tether_tool_search_files(TetherConfig *cfg, const char *origin,
                             const Json *args, StrBuf *out,
                             char *summary, size_t summary_len) {
    const char *query = json_get_string(args, "query", NULL);
    if (!query || !*query) {
        sb_puts(out, "search_files: missing required argument 'query'.");
        return 1;
    }
    char canon[TETHER_PATH_MAX];
    if (!confine_named_or_explain(cfg, args, "path", "search_files",
                                  out, canon, sizeof canon))
        return 1;
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "search_files %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo root_fi;
    fs_info(canon, &root_fi);
    if (!root_fi.exists || !root_fi.is_dir) {
        sb_printf(out, "search_files: '%s' is not a readable directory.",
                  canon);
        return 1;
    }
    SearchCtx c;
    memset(&c, 0, sizeof c);
    c.cfg = cfg;
    c.out = out;
    c.query = query;
    c.glob = json_get_bool(args, "glob", 0);
    c.ci = !json_get_bool(args, "case_sensitive", 0);
    WalkState ws;
    memset(&ws, 0, sizeof ws);
    ws.visit_cap = SEARCH_VISIT_CAP;
    c.ws = &ws;
    sb_printf(out, "search_files: query '%s' under %s\n", query, canon);
    walk_rec(&ws, canon, 0, search_cb, &c);
    sb_printf(out,
              "search_files: %d hit(s) in %d file(s); %d file(s) scanned\n",
              c.hits, c.files_with_hits, c.files_scanned);
    if (c.skipped_binary || c.skipped_oversize || c.skipped_escape ||
        c.skipped_unreadable)
        sb_printf(out,
                  "[skipped: %d binary, %d over the 1 MiB scan cap, "
                  "%d escaping the roots, %d unreadable]\n",
                  c.skipped_binary, c.skipped_oversize, c.skipped_escape,
                  c.skipped_unreadable);
    if (c.hits >= SEARCH_HITS_CAP)
        sb_printf(out, "[results capped at %d hits]\n", SEARCH_HITS_CAP);
    if (c.files_scanned >= SEARCH_FILES_CAP)
        sb_printf(out, "[scan capped at %d files]\n", SEARCH_FILES_CAP);
    if (ws.capped)
        sb_printf(out, "[scan capped at %d entries visited]\n",
                  SEARCH_VISIT_CAP);
    return 0;
}

/* ---------------- find_files ---------------- */

typedef struct {
    WalkState *ws;
    StrBuf *out;
    const char *pattern;
    int ci;
    int matches;
} FindCtx;

static void find_cb(const char *path, const char *name,
                    const FsInfo *fi, void *vctx) {
    FindCtx *c = (FindCtx *)vctx;
    if (!tether_glob_match(c->pattern, name, 1, c->ci)) return;
    if (c->matches >= FIND_HITS_CAP) {
        c->ws->stop = 1;
        return;
    }
    c->matches++;
    if (fi->is_dir)
        sb_printf(c->out, "dir\t%s\n", path);
    else if (fi->is_reg)
        sb_printf(c->out, "file\t%lld\t%s\n", fi->size, path);
    else
        sb_printf(c->out, "other\t%s\n", path);
}

int tether_tool_find_files(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    const char *pattern = json_get_string(args, "pattern", "*");
    if (!pattern || !*pattern) pattern = "*";
    char canon[TETHER_PATH_MAX];
    if (!confine_named_or_explain(cfg, args, "path", "find_files",
                                  out, canon, sizeof canon))
        return 1;
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "find_files %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo root_fi;
    fs_info(canon, &root_fi);
    if (!root_fi.exists || !root_fi.is_dir) {
        sb_printf(out, "find_files: '%s' is not a readable directory.",
                  canon);
        return 1;
    }
    FindCtx c;
    memset(&c, 0, sizeof c);
    c.out = out;
    c.pattern = pattern;
    c.ci = !json_get_bool(args, "case_sensitive", 0);
    WalkState ws;
    memset(&ws, 0, sizeof ws);
    ws.visit_cap = FIND_VISIT_CAP;
    c.ws = &ws;
    sb_printf(out, "path: %s\npattern: %s\n", canon, pattern);
    walk_rec(&ws, canon, 0, find_cb, &c);
    sb_printf(out, "matches: %d\n", c.matches);
    if (c.matches >= FIND_HITS_CAP)
        sb_printf(out, "[results capped at %d matches]\n", FIND_HITS_CAP);
    if (ws.capped)
        sb_printf(out, "[scan capped at %d entries visited]\n",
                  FIND_VISIT_CAP);
    return 0;
}

/* ---------------- tail_file ---------------- */

static int seek_to(FILE *f, long long off) {
#ifdef _WIN32
    return _fseeki64(f, off, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)off, SEEK_SET) == 0;
#endif
}

static long long stream_size(FILE *f) {
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return -1;
    return _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END) != 0) return -1;
    return (long long)ftello(f);
#endif
}

/* Stored bytes per line. A line is consumed to its newline
 * however long it is, but past this cap the bytes are dropped,
 * not buffered: display truncates at TAIL_LINE_CAP anyway, and
 * without a store cap a one-line file of any size (a minified
 * bundle, a base64 blob) would be buffered whole, breaking the
 * streaming promise tail_file's last-N pass makes. */
#define TAIL_LINE_STORE_CAP (1024 * 1024)

/* Read one line (newline stripped) into a fresh malloc'd buffer;
 * NULL at EOF with nothing read. At most TAIL_LINE_STORE_CAP
 * bytes of the line are stored; len_out reports the stored
 * length, which is all emit_line ever needs. */
static char *read_line_dyn(FILE *f, size_t *len_out) {
    size_t cap = 256, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    int ch, any = 0;
    while ((ch = fgetc(f)) != EOF) {
        any = 1;
        if (ch == '\n') break;
        if (len >= TAIL_LINE_STORE_CAP) continue; /* consume, don't store */
        if (len + 1 >= cap) {
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                return NULL;
            }
            buf = nb;
        }
        buf[len++] = (char)ch;
    }
    if (!any) {
        free(buf);
        return NULL;
    }
    buf[len] = '\0';
    if (len_out) *len_out = len;
    return buf;
}

static void emit_line(StrBuf *out, const char *line, size_t len) {
    if (len && line[len - 1] == '\r') len--;
    if (len > TAIL_LINE_CAP) {
        sb_putn(out, line, TAIL_LINE_CAP);
        sb_puts(out, " [line truncated at 2048 chars]\n");
    } else {
        sb_putn(out, line, len);
        sb_putc(out, '\n');
    }
}

int tether_tool_tail_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_named_or_explain(cfg, args, "path", "tail_file",
                                  out, canon, sizeof canon))
        return 1;
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "tail_file %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo fi;
    fs_info(canon, &fi);
    if (!fi.exists || !fi.is_reg) {
        sb_printf(out, "tail_file: '%s' is not a readable file.", canon);
        return 1;
    }
    double lines_d = json_get_number(args, "lines", 50);
    int want = (int)lines_d;
    if (want < 1) want = 1;
    if (want > TAIL_LINES_MAX) want = TAIL_LINES_MAX;
    double from_d = json_get_number(args, "from_line", 0);
    FILE *f = fopen(canon, "rb");
    if (!f) {
        sb_printf(out, "tail_file: '%s' could not be opened.", canon);
        return 1;
    }
    if (from_d >= 1) {
        long long from = (long long)from_d;
        sb_printf(out, "tail_file: %s from line %lld (up to %d lines)\n",
                  canon, from, want);
        long long lineno = 0;
        int shown = 0, eof = 0;
        for (;;) {
            size_t len = 0;
            char *line = read_line_dyn(f, &len);
            if (!line) {
                eof = 1;
                break;
            }
            lineno++;
            if (lineno >= from) {
                emit_line(out, line, len);
                shown++;
                free(line);
                if (shown >= want) break;
            } else {
                free(line);
            }
        }
        fclose(f);
        if (eof) sb_puts(out, "[end of file]\n");
        return 0;
    }
    /* Last-N: one streaming pass collecting the offsets of the
     * last want+1 line starts in a ring; the file's bytes are
     * never all in memory, however large it is. */
    long long size = stream_size(f);
    if (size < 0 || !seek_to(f, 0)) {
        fclose(f);
        sb_printf(out, "tail_file: '%s' could not be measured.", canon);
        return 1;
    }
    long long slots = (long long)want + 1;
    long long *ring = (long long *)malloc(sizeof(long long) * (size_t)slots);
    if (!ring) {
        fclose(f);
        sb_puts(out, "tail_file: out of memory.");
        return 1;
    }
    long long starts = 0; /* line-start records seen (line 1 + per \n) */
    long long cur = 0;
    int last = -1;
    if (size > 0) {
        ring[0] = 0;
        starts = 1;
    }
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            if (chunk[i] == '\n') {
                ring[starts % slots] = cur + (long long)i + 1;
                starts++;
            }
            last = (unsigned char)chunk[i];
        }
        cur += (long long)n;
    }
    long long lines_total;
    if (size == 0)
        lines_total = 0;
    else if (last == '\n')
        lines_total = starts - 1; /* the last record is a phantom */
    else
        lines_total = starts;
    long long shown = lines_total < want ? lines_total : want;
    sb_printf(out, "tail_file: last %lld of %lld line(s) in %s "
                   "(%lld bytes)\n",
              shown, lines_total, canon, size);
    if (lines_total > 0) {
        long long rec = lines_total - shown; /* record index of line 1 shown */
        long long off = ring[rec % slots];
        if (!seek_to(f, off)) {
            free(ring);
            fclose(f);
            sb_printf(out, "tail_file: '%s' could not be re-read.", canon);
            return 1;
        }
        for (long long i = 0; i < shown; i++) {
            size_t len = 0;
            char *line = read_line_dyn(f, &len);
            if (!line) break;
            emit_line(out, line, len);
            free(line);
        }
    }
    free(ring);
    fclose(f);
    return 0;
}

/* ---------------- file_hash ---------------- */

int tether_tool_file_hash(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_named_or_explain(cfg, args, "path", "file_hash",
                                  out, canon, sizeof canon))
        return 1;
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "file_hash %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo fi;
    fs_info(canon, &fi);
    if (!fi.exists || !fi.is_reg) {
        sb_printf(out, "file_hash: '%s' is not a readable file.", canon);
        return 1;
    }
    FILE *f = fopen(canon, "rb");
    if (!f) {
        sb_printf(out, "file_hash: '%s' could not be opened.", canon);
        return 1;
    }
    TetherSha256 ctx;
    tether_sha256_init(&ctx);
    unsigned char block[COPY_CHUNK];
    size_t n;
    long long total = 0;
    while ((n = fread(block, 1, sizeof block, f)) > 0) {
        tether_sha256_update(&ctx, block, n);
        total += (long long)n;
    }
    int read_err = ferror(f) != 0;
    fclose(f);
    if (read_err) {
        sb_printf(out, "file_hash: '%s' could not be read to the end.",
                  canon);
        return 1;
    }
    unsigned char digest[32];
    tether_sha256_final(&ctx, digest);
    char hex[65];
    tether_hex_encode(digest, 32, hex);
    sb_printf(out, "path: %s\nsize: %lld\nsha256: %s\n", canon, total, hex);
    return 0;
}

/* ---------------- file_info ---------------- */

/* Boundary-aware prefix test, mirroring core.c's path_within. */
static const char *root_containing(TetherConfig *cfg, const char *canon) {
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    for (int i = 0; i < cfg->file_root_count; i++) {
        const char *root = cfg->file_roots[i];
        size_t rl = strlen(root);
        if (rl == 0) continue;
        if (strcmp(canon, root) == 0) return root;
        if (root[rl - 1] == sep) {
            if (strncmp(canon, root, rl) == 0) return root;
        } else if (strncmp(canon, root, rl) == 0 && canon[rl] == sep) {
            return root;
        }
    }
    return NULL;
}

int tether_tool_file_info(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_named_or_explain(cfg, args, "path", "file_info",
                                  out, canon, sizeof canon))
        return 1;
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "file_info %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo fi;
    fs_info(canon, &fi);
    if (!fi.exists) {
        sb_printf(out, "file_info: '%s' does not exist.", canon);
        return 1;
    }
    char when[64];
    format_utc(fi.mtime, when, sizeof when);
    sb_printf(out, "path: %s\n", canon);
    sb_printf(out, "type: %s\n",
              fi.is_dir ? "directory" : fi.is_reg ? "file" : "other");
    if (fi.is_reg) sb_printf(out, "size: %lld\n", fi.size);
    sb_printf(out, "modified: %s\n", when);
    const char *root = root_containing(cfg, canon);
    if (root)
        sb_printf(out, "inside_file_root: yes (root: %s)\n", root);
    else
        sb_puts(out, "inside_file_root: no\n");
    return 0;
}

/* ---------------- copy_file / move_file ---------------- */

/* Stream src into a staging sibling of dst, then rename over
 * dst: the destination appears whole or not at all (the
 * write_file discipline). A planted link at the staging path
 * fails the copy, never redirects it. */
static int do_copy(const char *tool, const char *src, const char *dst,
                   int overwrite, StrBuf *out, long long *bytes_out) {
    char tmp[TETHER_PATH_MAX + 64];
    if (snprintf(tmp, sizeof tmp, "%s.tether-tmp", dst) >= (int)sizeof tmp) {
        sb_printf(out, "%s: destination path too long.", tool);
        return 1;
    }
    FILE *in = fopen(src, "rb");
    if (!in) {
        sb_printf(out, "%s: source '%s' could not be opened.", tool, src);
        return 1;
    }
#ifdef _WIN32
    DWORD tmp_attrs = GetFileAttributesA(tmp);
    if (tmp_attrs != INVALID_FILE_ATTRIBUTES &&
        (tmp_attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        fclose(in);
        sb_printf(out,
                  "%s: the staging file beside '%s' is a link (reparse "
                  "point); refusing to follow it, since it could point "
                  "outside the file roots. Remove the link and retry.",
                  tool, dst);
        return 1;
    }
    HANDLE h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fclose(in);
        sb_printf(out,
                  "%s: could not create a staging file beside '%s' (the "
                  "parent directory must exist and be inside a root).",
                  tool, dst);
        return 1;
    }
    unsigned char *block = (unsigned char *)malloc(COPY_CHUNK);
    if (!block) {
        CloseHandle(h);
        DeleteFileA(tmp);
        fclose(in);
        sb_printf(out, "%s: out of memory.", tool);
        return 1;
    }
    long long total = 0;
    int ok = 1;
    size_t n;
    while ((n = fread(block, 1, COPY_CHUNK, in)) > 0) {
        size_t off = 0;
        while (off < n) {
            DWORD wrote = 0;
            if (!WriteFile(h, block + off, (DWORD)(n - off), &wrote, NULL) ||
                wrote == 0) {
                ok = 0;
                break;
            }
            off += wrote;
        }
        if (!ok) break;
        total += (long long)n;
    }
    if (ferror(in)) ok = 0;
    free(block);
    fclose(in);
    CloseHandle(h);
    if (!ok || !MoveFileExA(tmp, dst,
                            MOVEFILE_WRITE_THROUGH |
                                (overwrite ? MOVEFILE_REPLACE_EXISTING : 0))) {
        DeleteFileA(tmp);
        sb_printf(out, "%s: failed copying '%s' to '%s'.", tool, src, dst);
        return 1;
    }
#else
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW |
                       O_NONBLOCK, 0600);
    if (fd < 0) {
        fclose(in);
        if (errno == ELOOP) {
            sb_printf(out,
                      "%s: the staging file beside '%s' is a symbolic "
                      "link; refusing to follow it, since it could point "
                      "outside the file roots. Remove the link and retry.",
                      tool, dst);
        } else {
            sb_printf(out,
                      "%s: could not create a staging file beside '%s' "
                      "(the parent directory must exist and be inside a "
                      "root).", tool, dst);
        }
        return 1;
    }
    struct stat staging_st;
    if (fstat(fd, &staging_st) != 0 || !S_ISREG(staging_st.st_mode)) {
        close(fd);
        unlink(tmp);
        fclose(in);
        sb_printf(out,
                  "%s: the staging path beside '%s' is not a regular "
                  "file; refusing to write through it.", tool, dst);
        return 1;
    }
    unsigned char *block = (unsigned char *)malloc(COPY_CHUNK);
    if (!block) {
        close(fd);
        unlink(tmp);
        fclose(in);
        sb_printf(out, "%s: out of memory.", tool);
        return 1;
    }
    long long total = 0;
    int ok = 1;
    size_t n;
    while ((n = fread(block, 1, COPY_CHUNK, in)) > 0) {
        size_t off = 0;
        while (off < n) {
            ssize_t w = write(fd, block + off, n - off);
            if (w <= 0) {
                ok = 0;
                break;
            }
            off += (size_t)w;
        }
        if (!ok) break;
        total += (long long)n;
    }
    if (ferror(in)) ok = 0;
    free(block);
    fclose(in);
    if (close(fd) != 0) ok = 0;
    if (!ok) {
        unlink(tmp);
        sb_printf(out, "%s: failed copying '%s' to '%s'.", tool, src, dst);
        return 1;
    }
    if (!overwrite) {
        /* The no-overwrite refusal was checked before the copy
         * began, and POSIX rename() replaces unconditionally: a
         * destination created during the copy (the window is the
         * whole copy) would be silently destroyed. link() fails
         * with EEXIST instead, atomically, so the refusal holds
         * at the moment of arrival too; the staging name is then
         * unlinked. (Windows needs no such guard: MoveFileExA
         * without REPLACE_EXISTING already fails.) */
        if (link(tmp, dst) != 0) {
            int e = errno;
            unlink(tmp);
            if (e == EEXIST)
                sb_printf(out,
                          "%s: destination '%s' already exists. Pass "
                          "\"overwrite\": true to replace it.",
                          tool, dst);
            else
                sb_printf(out, "%s: failed copying '%s' to '%s'.",
                          tool, src, dst);
            return 1;
        }
        unlink(tmp);
    } else if (rename(tmp, dst) != 0) {
        unlink(tmp);
        sb_printf(out, "%s: failed copying '%s' to '%s'.", tool, src, dst);
        return 1;
    }
#endif
    if (bytes_out) *bytes_out = total;
    return 0;
}

/* Confine and validate both endpoints of a copy/move. On success
 * src and dst hold canonical paths and 1 is returned. */
static int confine_pair_or_explain(TetherConfig *cfg, const Json *args,
                                   const char *tool, StrBuf *out,
                                   char *src, size_t src_len,
                                   char *dst, size_t dst_len,
                                   int *overwrite_out) {
    if (!confine_named_or_explain(cfg, args, "path", tool, out,
                                  src, src_len))
        return 0;
    if (!confine_named_or_explain(cfg, args, "destination", tool, out,
                                  dst, dst_len))
        return 0;
    *overwrite_out = json_get_bool(args, "overwrite", 0);
    if (strcmp(src, dst) == 0) {
        sb_printf(out, "%s: source and destination are the same path "
                       "('%s').", tool, src);
        return 0;
    }
    FsInfo dfi;
    fs_info(dst, &dfi);
    if (dfi.exists && dfi.is_dir) {
        sb_printf(out, "%s: destination '%s' is a directory.", tool, dst);
        return 0;
    }
    if (dfi.exists && !*overwrite_out) {
        sb_printf(out,
                  "%s: destination '%s' already exists. Pass "
                  "\"overwrite\": true to replace it.", tool, dst);
        return 0;
    }
    return 1;
}

int tether_tool_copy_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    char src[TETHER_PATH_MAX], dst[TETHER_PATH_MAX];
    int overwrite = 0;
    if (!confine_pair_or_explain(cfg, args, "copy_file", out,
                                 src, sizeof src, dst, sizeof dst,
                                 &overwrite))
        return 1;
    if (summary)
        snprintf(summary, summary_len, "copy_file %s -> %s", src, dst);
    char subject[TETHER_PATH_MAX * 2 + 32];
    snprintf(subject, sizeof subject, "copy_file %s -> %s", src, dst);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo sfi;
    fs_info(src, &sfi);
    if (!sfi.exists) {
        sb_printf(out, "copy_file: source '%s' does not exist.", src);
        return 1;
    }
    if (!sfi.is_reg) {
        sb_printf(out,
                  "copy_file: source '%s' is not a regular file; "
                  "directories are not copied.", src);
        return 1;
    }
    long long bytes = 0;
    if (do_copy("copy_file", src, dst, overwrite, out, &bytes) != 0)
        return 1;
    sb_printf(out, "copy_file: copied %lld bytes from %s to %s\n",
              bytes, src, dst);
    return 0;
}

int tether_tool_move_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    char src[TETHER_PATH_MAX], dst[TETHER_PATH_MAX];
    int overwrite = 0;
    if (!confine_pair_or_explain(cfg, args, "move_file", out,
                                 src, sizeof src, dst, sizeof dst,
                                 &overwrite))
        return 1;
    if (summary)
        snprintf(summary, summary_len, "move_file %s -> %s", src, dst);
    char subject[TETHER_PATH_MAX * 2 + 32];
    snprintf(subject, sizeof subject, "move_file %s -> %s", src, dst);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo sfi;
    fs_info(src, &sfi);
    if (!sfi.exists) {
        sb_printf(out, "move_file: source '%s' does not exist.", src);
        return 1;
    }
    if (!sfi.is_reg && !sfi.is_dir) {
        sb_printf(out, "move_file: source '%s' is not a file or "
                       "directory.", src);
        return 1;
    }
    if (sfi.is_dir) {
        /* A directory may never be moved into its own subtree. */
#ifdef _WIN32
        const char sep = '\\';
#else
        const char sep = '/';
#endif
        size_t sl = strlen(src);
        if (strncmp(dst, src, sl) == 0 && dst[sl] == sep) {
            sb_printf(out,
                      "move_file: destination '%s' is inside the "
                      "directory being moved ('%s').", dst, src);
            return 1;
        }
    }
    int renamed;
    int cross_device = 0;
#ifdef _WIN32
    renamed = MoveFileExA(src, dst,
                          MOVEFILE_WRITE_THROUGH |
                              (overwrite ? MOVEFILE_REPLACE_EXISTING : 0)) != 0;
    if (!renamed) {
        DWORD err = GetLastError();
        cross_device = (err == ERROR_NOT_SAME_DEVICE);
    }
#else
    renamed = rename(src, dst) == 0;
    if (!renamed) cross_device = (errno == EXDEV);
#endif
    if (renamed) {
        sb_printf(out, "move_file: moved %s to %s\n", src, dst);
        return 0;
    }
    if (!cross_device) {
        sb_printf(out, "move_file: could not move '%s' to '%s'.", src, dst);
        return 1;
    }
    /* Cross-volume fallback: copy whole, then remove the
     * original. Both paths are confined, and the removal is the
     * second half of the move, never a standalone delete. */
    if (sfi.is_dir) {
        sb_printf(out,
                  "move_file: '%s' is a directory on another volume; "
                  "directories are not moved across volumes.", src);
        return 1;
    }
    long long bytes = 0;
    if (do_copy("move_file", src, dst, overwrite, out, &bytes) != 0)
        return 1;
#ifdef _WIN32
    int removed = DeleteFileA(src) != 0;
#else
    int removed = unlink(src) == 0;
#endif
    if (!removed) {
        sb_printf(out,
                  "move_file: copied %lld bytes to '%s', but the "
                  "original at '%s' could not be removed; both copies "
                  "now exist.", bytes, dst, src);
        return 1;
    }
    sb_printf(out,
              "move_file: moved %s to %s (%lld bytes; cross-volume, so "
              "the copy was made first and the original removed)\n",
              src, dst, bytes);
    return 0;
}

/* ---------------- make_dir ---------------- */

/* Confinement for a path whose tail may not exist yet (make_dir
 * with parents): tether_confine_path canonicalizes through the
 * parent, so it cannot speak for a chain of missing directories.
 * This variant canonicalizes the longest EXISTING ancestor,
 * confines that, and re-joins the remaining components
 * lexically. A "." or ".." component in the non-existing tail
 * is refused outright: the tail may only descend from the
 * confined ancestor, never climb out of it. The existing part
 * is fully canonicalized, so no link in it is followed either. */
static int confine_for_create_or_explain(TetherConfig *cfg,
                                         const char *path,
                                         const char *tool, StrBuf *out,
                                         char *canon, size_t canon_len) {
    if (!path || !*path) {
        sb_printf(out, "%s: missing required argument 'path'.", tool);
        return 0;
    }
    if (cfg->file_root_count == 0) {
        sb_printf(out,
                  "%s: no file roots are configured on this machine, so the "
                  "file tools refuse every call. The owner can add file_root "
                  "lines to tether.conf in the Muse Tether data directory.",
                  tool);
        return 0;
    }
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    char work[TETHER_PATH_MAX];
    char tail[TETHER_PATH_MAX];
    tail[0] = '\0';
    if (snprintf(work, sizeof work, "%s", path) >= (int)sizeof work) {
        sb_printf(out, "%s: '%s' is too long to confine.", tool, path);
        return 0;
    }
    char acanon[TETHER_PATH_MAX];
    for (;;) {
        if (tether_canonicalize(work, acanon, sizeof acanon)) break;
        const char *slash = strrchr(work, sep);
#ifdef _WIN32
        if (!slash) slash = strrchr(work, '/');
#endif
        if (!slash || slash == work) {
            sb_printf(out,
                      "%s: '%s' is outside the configured file roots. "
                      "The file tools may only touch paths inside a "
                      "file_root from tether.conf.", tool, path);
            return 0;
        }
        const char *comp = slash + 1;
        if (strcmp(comp, "..") == 0 || strcmp(comp, ".") == 0) {
            sb_printf(out,
                      "%s: '%s' climbs through '%s' in a part of the "
                      "path that does not exist yet; refusing to "
                      "resolve it.", tool, path, comp);
            return 0;
        }
        char ntail[TETHER_PATH_MAX];
        if (tail[0]) {
            if (snprintf(ntail, sizeof ntail, "%s%c%s", comp, sep, tail) >=
                (int)sizeof ntail)
                return 0;
        } else {
            if (snprintf(ntail, sizeof ntail, "%s", comp) >=
                (int)sizeof ntail)
                return 0;
        }
        snprintf(tail, sizeof tail, "%s", ntail);
        size_t cut = (size_t)(slash - work);
        if (cut == 0) cut = 1; /* "/leaf": the ancestor is "/" */
        work[cut] = '\0';
    }
    if (!root_containing(cfg, acanon)) {
        sb_printf(out,
                  "%s: '%s' is outside the configured file roots. The "
                  "file tools may only touch paths inside a file_root "
                  "from tether.conf.", tool, path);
        return 0;
    }
    if (tail[0]) {
        if (snprintf(canon, canon_len, "%s%c%s", acanon, sep, tail) >=
            (int)canon_len)
            return 0;
    } else {
        if (snprintf(canon, canon_len, "%s", acanon) >= (int)canon_len)
            return 0;
    }
    return 1;
}

static int mkdir_one(const char *path) {
#ifdef _WIN32
    if (CreateDirectoryA(path, NULL)) return 0;
    return GetLastError() == ERROR_ALREADY_EXISTS ? 1 : -1;
#else
    if (mkdir(path, 0777) == 0) return 0;
    return errno == EEXIST ? 1 : -1;
#endif
}

int tether_tool_make_dir(TetherConfig *cfg, const char *origin,
                         const Json *args, StrBuf *out,
                         char *summary, size_t summary_len) {
    int parents = json_get_bool(args, "parents", 0);
    char canon[TETHER_PATH_MAX];
    if (parents) {
        const char *path = json_get_string(args, "path", NULL);
        if (!confine_for_create_or_explain(cfg, path, "make_dir", out,
                                           canon, sizeof canon))
            return 1;
    } else {
        if (!confine_named_or_explain(cfg, args, "path", "make_dir",
                                      out, canon, sizeof canon))
            return 1;
    }
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "make_dir %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    FsInfo fi;
    fs_info(canon, &fi);
    if (fi.exists && fi.is_dir) {
        sb_printf(out, "make_dir: '%s' already exists as a directory.\n",
                  canon);
        return 0;
    }
    if (fi.exists) {
        sb_printf(out, "make_dir: '%s' exists and is not a directory.",
                  canon);
        return 1;
    }
    if (parents) {
        /* Create each prefix of the (already confined, already
         * canonical) path in turn. */
        char buf[TETHER_PATH_MAX];
        snprintf(buf, sizeof buf, "%s", canon);
#ifdef _WIN32
        const char sep = '\\';
        size_t start = (buf[0] && buf[1] == ':') ? 3 : 0;
#else
        const char sep = '/';
        size_t start = 1; /* past the leading '/' */
#endif
        for (size_t i = start; buf[i]; i++) {
            if (buf[i] == sep) {
                buf[i] = '\0';
                int rc = mkdir_one(buf);
                if (rc < 0) {
                    sb_printf(out,
                              "make_dir: could not create '%s' on the "
                              "way to '%s'.", buf, canon);
                    buf[i] = sep;
                    return 1;
                }
                buf[i] = sep;
            }
        }
    }
    int rc = mkdir_one(canon);
    if (rc < 0) {
        sb_printf(out,
                  "make_dir: could not create '%s'%s.", canon,
                  parents ? "" :
                            " (the parent directory must exist; pass "
                            "\"parents\": true to create the chain)");
        return 1;
    }
    sb_printf(out, "make_dir: created directory %s\n", canon);
    return 0;
}

/* ---------------- fragment: registration + dispatch ---------------- */

int tether_file_register(void) { return 8; }

int tether_file_tool_call(TetherConfig *cfg, const char *origin,
                          const char *name, const Json *args,
                          StrBuf *out,
                          char *summary, size_t summary_len) {
    if (!name) return -1;
    if (strcmp(name, "search_files") == 0)
        return tether_tool_search_files(cfg, origin, args, out,
                                        summary, summary_len);
    if (strcmp(name, "find_files") == 0)
        return tether_tool_find_files(cfg, origin, args, out,
                                      summary, summary_len);
    if (strcmp(name, "tail_file") == 0)
        return tether_tool_tail_file(cfg, origin, args, out,
                                     summary, summary_len);
    if (strcmp(name, "file_hash") == 0)
        return tether_tool_file_hash(cfg, origin, args, out,
                                     summary, summary_len);
    if (strcmp(name, "file_info") == 0)
        return tether_tool_file_info(cfg, origin, args, out,
                                     summary, summary_len);
    if (strcmp(name, "copy_file") == 0)
        return tether_tool_copy_file(cfg, origin, args, out,
                                     summary, summary_len);
    if (strcmp(name, "move_file") == 0)
        return tether_tool_move_file(cfg, origin, args, out,
                                     summary, summary_len);
    if (strcmp(name, "make_dir") == 0)
        return tether_tool_make_dir(cfg, origin, args, out,
                                    summary, summary_len);
    return -1;
}

const char TETHER_FILE_TOOLS_JSON[] =
    "["
    "{\"name\":\"search_files\","
    "\"description\":\"Search the text files under a directory inside a configured file root for a substring (default, case-insensitive) or, with glob true, a glob pattern (* and ?). Returns path:line: excerpt hits. Binary files, files over 1 MiB, and files escaping the roots are skipped and counted. Results are capped at 100 hits over at most 2000 files scanned; a cap that cuts the result is stated in the output. Governed by the permission model (gate subject 'search_files <path>') and confined to the file_root entries in tether.conf.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Directory to search under, inside a configured file root.\"},"
    "\"query\":{\"type\":\"string\",\"description\":\"Substring to find, or a glob pattern when glob is true.\"},"
    "\"glob\":{\"type\":\"boolean\",\"description\":\"Treat query as a glob pattern (default false).\"},"
    "\"case_sensitive\":{\"type\":\"boolean\",\"description\":\"Match case exactly (default false).\"}"
    "},\"required\":[\"path\",\"query\"]}},"
    "{\"name\":\"find_files\","
    "\"description\":\"Find files and directories by name glob (* and ?) under a directory inside a configured file root. Returns matching paths with sizes, capped at 500 matches over at most 20000 entries visited; a cap that cuts the result is stated in the output. Governed by the permission model (gate subject 'find_files <path>') and confined to the file roots.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Directory to search under, inside a configured file root.\"},"
    "\"pattern\":{\"type\":\"string\",\"description\":\"Name glob (default '*').\"},"
    "\"case_sensitive\":{\"type\":\"boolean\",\"description\":\"Match case exactly (default false).\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"tail_file\","
    "\"description\":\"Read the end of a text file inside a configured file root: the last N lines (default 50, max 500), located by a streaming offset pass so a huge file is never loaded whole; or, with from_line, up to N lines starting at that 1-based line. Lines are shown to at most 2048 chars each, marked when truncated. Governed by the permission model (gate subject 'tail_file <path>') and confined to the file roots.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"File to read, inside a configured file root.\"},"
    "\"lines\":{\"type\":\"number\",\"description\":\"Number of lines (default 50, range 1..500).\"},"
    "\"from_line\":{\"type\":\"number\",\"description\":\"Start at this 1-based line instead of the end of the file.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"file_hash\","
    "\"description\":\"SHA-256 of a file inside a configured file root, streamed in 64 KiB chunks so files of any size hash without being loaded whole. Returns the path, byte size, and lowercase hex digest. Governed by the permission model (gate subject 'file_hash <path>') and confined to the file roots.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"File to hash, inside a configured file root.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"file_info\","
    "\"description\":\"Facts about one path inside a configured file root: its canonical path, type (file, directory, or other), size in bytes for a file, modified time in UTC, and the file root it lies inside. Governed by the permission model (gate subject 'file_info <path>') and confined to the file roots.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Path to describe, inside a configured file root.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"copy_file\","
    "\"description\":\"Copy one regular file between two paths, both inside the configured file roots. The copy lands whole via a staging sibling and a rename, never torn. An existing destination is refused unless overwrite is true. Governed by the permission model (gate subject 'copy_file <source> -> <destination>') and confined to the file roots. There is no delete operation.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Source file, inside a configured file root.\"},"
    "\"destination\":{\"type\":\"string\",\"description\":\"Destination path, inside a configured file root.\"},"
    "\"overwrite\":{\"type\":\"boolean\",\"description\":\"Replace an existing destination (default false).\"}"
    "},\"required\":[\"path\",\"destination\"]}},"
    "{\"name\":\"move_file\","
    "\"description\":\"Move a file or directory between two paths, both inside the configured file roots. An existing destination is refused unless overwrite is true. A cross-volume move falls back to copying whole and then removing the original, and says so; directories are not moved across volumes. Governed by the permission model (gate subject 'move_file <source> -> <destination>') and confined to the file roots. There is no delete operation; the fallback removal is the second half of the move itself.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Source path, inside a configured file root.\"},"
    "\"destination\":{\"type\":\"string\",\"description\":\"Destination path, inside a configured file root.\"},"
    "\"overwrite\":{\"type\":\"boolean\",\"description\":\"Replace an existing destination (default false).\"}"
    "},\"required\":[\"path\",\"destination\"]}},"
    "{\"name\":\"make_dir\","
    "\"description\":\"Create a directory inside a configured file root. With parents true, the whole missing chain is created; without it, the parent must already exist. An existing directory is reported, not an error. Governed by the permission model (gate subject 'make_dir <path>') and confined to the file roots.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Directory to create, inside a configured file root.\"},"
    "\"parents\":{\"type\":\"boolean\",\"description\":\"Create missing parent directories too (default false).\"}"
    "},\"required\":[\"path\"]}}"
    "]";
