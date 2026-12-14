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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
