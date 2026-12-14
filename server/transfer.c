/* transfer.c - see transfer.h and docs/TRANSFER.md.
 *
 * Gate subjects (grants.txt patterns match these, exact or with a
 * trailing '*' prefix, per server/core.c):
 *   transfer_begin   "transfer_begin <canonical path> (<size> bytes)"
 *   transfer_chunk   "transfer_chunk <canonical path> chunk <index>"
 *   transfer_finish  "transfer_finish <canonical path>"
 *   transfer_abort   "transfer_abort <canonical path>"
 *   transfer_status  "transfer_status <canonical path>"
 * A grant of "transfer_chunk <path>*" therefore covers every chunk
 * of one destination, and "transfer_*" covers a whole transfer. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "transfer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#endif

#define XFER_MAX_SLOTS 8
#define XFER_DEFAULT_CHUNK 65536
#define XFER_MIN_CHUNK 1024
#define XFER_MAX_CHUNK 262144
#define XFER_MAX_SIZE (512LL * 1024 * 1024) /* 512 MiB per transfer */
#define XFER_PART_SUFFIX ".tether-part"

typedef struct {
    int used;
    int complete; /* finished and renamed; kept for status */
    char id[17];
    char canon[TETHER_PATH_MAX];
    char part[TETHER_PATH_MAX + 32];
    char sha256[65];
    long long size;
    int chunk_size;
    long long chunk_count;
    long long received;         /* chunks present (bitmap popcount) */
    unsigned char *bitmap;      /* one bit per chunk */
    int verify_failed;          /* last finish failed verification */
} XferSlot;

static XferSlot g_slots[XFER_MAX_SLOTS];

/* ---------------- helpers ---------------- */

static int hex_ok_64(const char *s) {
    if (!s || strlen(s) != 64) return 0;
    for (int i = 0; i < 64; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return 0;
    }
    return 1;
}

static void make_id(const char *canon, const char *sha256,
                    long long size, char out[17]) {
    char seed[TETHER_PATH_MAX + 96];
    snprintf(seed, sizeof seed, "%s|%s|%lld", canon, sha256, size);
    char hex[65];
    tether_sha256_hex(seed, strlen(seed), hex);
    memcpy(out, hex, 16);
    out[16] = '\0';
}

static XferSlot *slot_by_canon(const char *canon) {
    for (int i = 0; i < XFER_MAX_SLOTS; i++)
        if (g_slots[i].used && strcmp(g_slots[i].canon, canon) == 0)
            return &g_slots[i];
    return NULL;
}

static XferSlot *slot_free(void) {
    for (int i = 0; i < XFER_MAX_SLOTS; i++)
        if (!g_slots[i].used) return &g_slots[i];
    return NULL;
}

static void slot_clear(XferSlot *s) {
    free(s->bitmap);
    memset(s, 0, sizeof *s);
}

static int bit_get(const XferSlot *s, long long i) {
    return (s->bitmap[i >> 3] >> (i & 7)) & 1;
}
static void bit_set(XferSlot *s, long long i) {
    s->bitmap[i >> 3] = (unsigned char)(s->bitmap[i >> 3] | (1u << (i & 7)));
}

static long long chunk_len_at(const XferSlot *s, long long index) {
    if (index < s->chunk_count - 1) return s->chunk_size;
    return s->size - index * (long long)s->chunk_size;
}

/* Is the staging sibling a link? (lstat on POSIX, the reparse
 * attribute on Windows.) The destination path is confined, but
 * the .tether-part staging sibling is opened by name: a planted
 * link there must never redirect a write outside the roots
 * (code review 2026-12-13, Finding 3). Used to refuse resuming
 * through a planted link and to word staging refusals. */
static int staging_is_link(const char *path) {
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
#endif
}

static long long file_size_of(const char *path) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad))
        return -1;
    return ((long long)fad.nFileSizeHigh << 32) | (long long)fad.nFileSizeLow;
#else
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (long long)st.st_size;
#endif
}

/* Hash a whole file, streaming. Returns 1 and the hex digest. */
static int hash_file(const char *path, char out_hex[65]) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    TetherSha256 ctx;
    tether_sha256_init(&ctx);
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        tether_sha256_update(&ctx, buf, n);
    int ok = !ferror(f);
    fclose(f);
    if (!ok) return 0;
    unsigned char digest[32];
    tether_sha256_final(&ctx, digest);
    tether_hex_encode(digest, 32, out_hex);
    return 1;
}

/* Write bytes at an absolute offset in the part file (created if
 * needed). Returns 1 on success. The staging sibling is opened
 * with symlink refusal (O_NOFOLLOW plus a regular-file check on
 * POSIX, a reparse-point pre-check on Windows): a planted link
 * fails the write instead of redirecting it outside the roots
 * (code review 2026-12-13, Finding 3). */
static int part_write(const char *part, long long offset,
                      const unsigned char *data, size_t len) {
#ifdef _WIN32
    if (staging_is_link(part)) return 0;
    HANDLE h = CreateFileA(part, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER pos;
    pos.QuadPart = offset;
    if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN)) {
        CloseHandle(h);
        return 0;
    }
    size_t off = 0;
    int ok = 1;
    while (off < len) {
        DWORD want = (DWORD)((len - off) > (1u << 30) ? (1u << 30) : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(h, data + off, want, &wrote, NULL) || wrote == 0) {
            ok = 0;
            break;
        }
        off += wrote;
    }
    CloseHandle(h);
    return ok;
#else
    int fd = open(part, O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK,
                  0600);
    if (fd < 0) return 0;
    struct stat fst;
    if (fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode)) {
        close(fd);
        return 0;
    }
    size_t off = 0;
    int ok = 1;
    while (off < len) {
        ssize_t w = pwrite(fd, data + off, len - off,
                           (off_t)(offset + (long long)off));
        if (w <= 0) { ok = 0; break; }
        off += (size_t)w;
    }
    if (close(fd) != 0) ok = 0;
    return ok;
#endif
}

static int part_create_empty(const char *part) {
#ifdef _WIN32
    if (staging_is_link(part)) return 0;
    HANDLE h = CreateFileA(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
#else
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW |
                       O_NONBLOCK, 0600);
    if (fd < 0) return 0;
    struct stat fst;
    int ok = fstat(fd, &fst) == 0 && S_ISREG(fst.st_mode);
    if (close(fd) != 0) ok = 0;
    return ok;
#endif
}

/* Confine args' "path" (same refusal wording as filetools.c). */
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

static void part_path_for(const char *canon, char *out, size_t out_len) {
    snprintf(out, out_len, "%s%s", canon, XFER_PART_SUFFIX);
}

/* Find or rebuild the slot for canon from an on-disk part file
 * whose manifest matches (resume after interruption or restart).
 * Returns the slot, or NULL when no matching live transfer. */
static XferSlot *slot_resume(TetherConfig *cfg, const char *canon,
                             const char *sha256, long long size,
                             int chunk_size) {
    (void)cfg;
    XferSlot *s = slot_by_canon(canon);
    if (s && !s->complete && strcmp(s->sha256, sha256) == 0 &&
        s->size == size && s->chunk_size == chunk_size)
        return s;
    if (s) { slot_clear(s); s = NULL; }
    char part[TETHER_PATH_MAX + 32];
    part_path_for(canon, part, sizeof part);
    /* Never resume through a planted link at the staging path:
     * its size would be the victim's, and the transfer would be
     * rebuilt on top of it (Finding 3). */
    if (staging_is_link(part)) return NULL;
    long long on_disk = file_size_of(part);
    if (on_disk < 0) return NULL;
    s = slot_free();
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->used = 1;
    snprintf(s->canon, sizeof s->canon, "%s", canon);
    snprintf(s->part, sizeof s->part, "%s", part);
    snprintf(s->sha256, sizeof s->sha256, "%s", sha256);
    s->size = size;
    s->chunk_size = chunk_size;
    s->chunk_count = size == 0 ? 0 : (size + chunk_size - 1) / chunk_size;
    make_id(canon, sha256, size, s->id);
    size_t bbytes = (size_t)((s->chunk_count + 7) / 8);
    s->bitmap = (unsigned char *)calloc(bbytes ? bbytes : 1, 1);
    if (!s->bitmap) { slot_clear(s); return NULL; }
    /* Only whole chunks on disk count as received; a torn tail
     * chunk is resent by the sender. */
    long long whole = on_disk / chunk_size;
    if (whole > s->chunk_count) whole = s->chunk_count;
    for (long long i = 0; i < whole; i++) {
        if (chunk_len_at(s, i) == chunk_size) { bit_set(s, i); s->received++; }
    }
    return s;
}

/* ---------------- transfer_begin ---------------- */

static int tool_begin(TetherConfig *cfg, const char *origin,
                      const Json *args, StrBuf *out,
                      char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "transfer_begin", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    double dsize = json_get_number(args, "size", -1);
    const char *sha = json_get_string(args, "sha256", NULL);
    if (dsize < 0 || dsize > (double)XFER_MAX_SIZE) {
        sb_printf(out, "transfer_begin: 'size' must be between 0 and %lld bytes.",
                  XFER_MAX_SIZE);
        return 1;
    }
    if (!hex_ok_64(sha)) {
        sb_puts(out, "transfer_begin: 'sha256' must be the manifest hash: "
                     "64 lowercase hex characters.");
        return 1;
    }
    long long size = (long long)dsize;
    int chunk_size = (int)json_get_number(args, "chunk_size", XFER_DEFAULT_CHUNK);
    if (chunk_size < XFER_MIN_CHUNK) chunk_size = XFER_MIN_CHUNK;
    if (chunk_size > XFER_MAX_CHUNK) chunk_size = XFER_MAX_CHUNK;

    char subject[TETHER_PATH_MAX + 64];
    snprintf(subject, sizeof subject, "transfer_begin %s (%lld bytes)",
             canon, size);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    long long chunk_count = size == 0 ? 0 : (size + chunk_size - 1) / chunk_size;
    if (summary)
        snprintf(summary, summary_len,
                 "transfer_begin %s (%lld bytes, %lld chunks, sha256 %.12s)",
                 canon, size, chunk_count, sha);

    /* Resume a matching incomplete transfer when one exists. */
    XferSlot *s = slot_resume(cfg, canon, sha, size, chunk_size);
    int resumed = (s != NULL);
    if (!s) {
        s = slot_by_canon(canon);
        if (s) slot_clear(s);
        s = slot_free();
        if (!s) {
            sb_puts(out, "transfer_begin: too many transfers in progress "
                         "(finish or abort one first).");
            return 1;
        }
        memset(s, 0, sizeof *s);
        s->used = 1;
        snprintf(s->canon, sizeof s->canon, "%s", canon);
        part_path_for(canon, s->part, sizeof s->part);
        snprintf(s->sha256, sizeof s->sha256, "%s", sha);
        s->size = size;
        s->chunk_size = chunk_size;
        s->chunk_count = chunk_count;
        make_id(canon, sha, size, s->id);
        size_t bbytes = (size_t)((chunk_count + 7) / 8);
        s->bitmap = (unsigned char *)calloc(bbytes ? bbytes : 1, 1);
        if (!s->bitmap) {
            slot_clear(s);
            sb_puts(out, "transfer_begin: out of memory.");
            return 1;
        }
        if (!part_create_empty(s->part)) {
            int link = staging_is_link(s->part);
            slot_clear(s);
            if (link) {
                sb_printf(out, "transfer_begin: the partial staging "
                               "file beside '%s' is a symbolic link; "
                               "refusing to follow it, since it could "
                               "point outside the file roots. Remove "
                               "the link and retry.", canon);
            } else {
                sb_printf(out, "transfer_begin: could not create the partial "
                               "file beside '%s' (the parent directory must "
                               "exist and be inside a root).", canon);
            }
            return 1;
        }
    }
    sb_printf(out,
              "transfer_id: %s\nstate: incomplete\npath: %s\nsize: %lld\n"
              "chunk_size: %d\nchunks: %lld\nreceived_chunks: %lld\n"
              "sha256: %s\nresumed: %s",
              s->id, canon, size, chunk_size, chunk_count, s->received,
              sha, resumed ? "yes" : "no");
    return 0;
}

/* ---------------- transfer_chunk ---------------- */

static int tool_chunk(TetherConfig *cfg, const char *origin,
                      const Json *args, StrBuf *out,
                      char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "transfer_chunk", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    double didx = json_get_number(args, "index", -1);
    const char *chunk_sha = json_get_string(args, "sha256", NULL);
    const char *data = json_get_string(args, "data", NULL);
    if (didx < 0 || !hex_ok_64(chunk_sha) || !data) {
        sb_puts(out, "transfer_chunk: requires 'index', a chunk 'sha256' "
                     "(64 lowercase hex), and base64 'data'.");
        return 1;
    }
    long long index = (long long)didx;
    char subject[TETHER_PATH_MAX + 64];
    snprintf(subject, sizeof subject, "transfer_chunk %s chunk %lld",
             canon, index);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    XferSlot *s = slot_by_canon(canon);
    if (!s || s->complete) {
        sb_printf(out, "transfer_chunk: no active transfer for '%s'. "
                       "Call transfer_begin first; the state is "
                       "incomplete only while a transfer is open.", canon);
        return 1;
    }
    if (index >= s->chunk_count) {
        sb_printf(out, "transfer_chunk: index %lld is outside this "
                       "transfer's %lld chunks.", index, s->chunk_count);
        return 1;
    }
    long long want = chunk_len_at(s, index);
    unsigned char *raw = (unsigned char *)malloc((size_t)s->chunk_size + 16);
    if (!raw) {
        sb_puts(out, "transfer_chunk: out of memory.");
        return 1;
    }
    long got = tether_b64_decode(data, raw, (size_t)s->chunk_size + 16);
    if (got != want) {
        free(raw);
        if (summary)
            snprintf(summary, summary_len,
                     "transfer_chunk %s chunk %lld REJECTED (length %ld, "
                     "want %lld)", canon, index, got, want);
        sb_printf(out, "transfer_chunk: chunk %lld decoded to %ld bytes, "
                       "expected %lld. Chunk rejected; nothing written.",
                  index, got, want);
        return 1;
    }
    char hex[65];
    tether_sha256_hex(raw, (size_t)got, hex);
    if (strcmp(hex, chunk_sha) != 0) {
        free(raw);
        if (summary)
            snprintf(summary, summary_len,
                     "transfer_chunk %s chunk %lld REJECTED (sha256 "
                     "mismatch)", canon, index);
        sb_printf(out, "transfer_chunk: chunk %lld failed its SHA-256 "
                       "check (declared %.12s..., computed %.12s...). "
                       "Chunk rejected; nothing written; the transfer "
                       "stays incomplete.", index, chunk_sha, hex);
        return 1;
    }
    if (summary)
        snprintf(summary, summary_len,
                 "transfer_chunk %s chunk %lld/%lld (%lld bytes, sha256 %.12s)",
                 canon, index, s->chunk_count, want, hex);
    if (!part_write(s->part, index * (long long)s->chunk_size, raw,
                    (size_t)got)) {
        free(raw);
        if (staging_is_link(s->part)) {
            sb_printf(out, "transfer_chunk: the partial staging file "
                           "for '%s' is a symbolic link; refusing to "
                           "write chunk %lld through it, since it "
                           "could point outside the file roots. The "
                           "chunk was not written.", canon, index);
        } else {
            sb_printf(out, "transfer_chunk: could not write chunk %lld to the "
                           "partial file.", index);
        }
        return 1;
    }
    free(raw);
    if (!bit_get(s, index)) {
        bit_set(s, index);
        s->received++;
    }
    s->verify_failed = 0;
    sb_printf(out,
              "transfer_id: %s\nstate: incomplete\nchunk: %lld\n"
              "received_chunks: %lld\nchunks: %lld",
              s->id, index, s->received, s->chunk_count);
    return 0;
}

/* ---------------- transfer_finish ---------------- */

static int tool_finish(TetherConfig *cfg, const char *origin,
                       const Json *args, StrBuf *out,
                       char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "transfer_finish", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "transfer_finish %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    XferSlot *s = slot_by_canon(canon);
    if (!s || s->complete) {
        sb_printf(out, "transfer_finish: no active transfer for '%s'.", canon);
        return 1;
    }
    if (summary)
        snprintf(summary, summary_len,
                 "transfer_finish %s (%lld bytes, %lld/%lld chunks)",
                 canon, s->size, s->received, s->chunk_count);
    if (s->received != s->chunk_count) {
        sb_printf(out, "transfer_finish: transfer %s is incomplete: "
                       "%lld of %lld chunks received. The destination "
                       "file has not been created; resume with "
                       "transfer_begin or remove the partial state "
                       "with transfer_abort.",
                  s->id, s->received, s->chunk_count);
        return 1;
    }
    long long on_disk = file_size_of(s->part);
    if (on_disk != s->size) {
        s->verify_failed = 1;
        sb_printf(out, "transfer_finish: FAILED verification for '%s': "
                       "partial file is %lld bytes, manifest says %lld. "
                       "The transfer is failed, not warned: the "
                       "destination file has not been created and the "
                       "partial state stays incomplete.", canon, on_disk,
                  s->size);
        return 1;
    }
    char hex[65];
    if (!hash_file(s->part, hex) || strcmp(hex, s->sha256) != 0) {
        s->verify_failed = 1;
        if (summary)
            snprintf(summary, summary_len,
                     "transfer_finish %s FAILED sha256 verification", canon);
        sb_printf(out, "transfer_finish: FAILED verification for '%s': "
                       "whole-file SHA-256 does not match the manifest "
                       "(manifest %.12s..., computed %.12s...). The "
                       "transfer is failed, not warned: the destination "
                       "file has not been created and the partial state "
                       "stays incomplete for resume or abort.",
                  canon, s->sha256, hex);
        return 1;
    }
    /* Verified end to end: the destination becomes visible whole,
     * by rename over any previous file (write_file discipline). */
#ifdef _WIN32
    if (!MoveFileExA(s->part, canon,
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        sb_printf(out, "transfer_finish: verified, but the rename to "
                       "'%s' failed; the partial file is kept.", canon);
        return 1;
    }
#else
    if (rename(s->part, canon) != 0) {
        sb_printf(out, "transfer_finish: verified, but the rename to "
                       "'%s' failed; the partial file is kept.", canon);
        return 1;
    }
#endif
    if (summary)
        snprintf(summary, summary_len,
                 "transfer_finish %s (%lld bytes, sha256 verified)",
                 canon, s->size);
    s->complete = 1;
    sb_printf(out,
              "transfer_id: %s\nstate: complete\npath: %s\nsize: %lld\n"
              "sha256: %s\nverified: yes",
              s->id, canon, s->size, s->sha256);
    return 0;
}

/* ---------------- transfer_abort ---------------- */

static int tool_abort(TetherConfig *cfg, const char *origin,
                      const Json *args, StrBuf *out,
                      char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "transfer_abort", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "transfer_abort %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    char part[TETHER_PATH_MAX + 32];
    part_path_for(canon, part, sizeof part);
    if (summary)
        snprintf(summary, summary_len, "transfer_abort %s", canon);
    XferSlot *s = slot_by_canon(canon);
    int had_slot = (s != NULL && !s->complete);
    if (s) slot_clear(s);
    int had_part = file_size_of(part) >= 0;
#ifdef _WIN32
    if (had_part) DeleteFileA(part);
#else
    if (had_part) unlink(part);
#endif
    if (!had_slot && !had_part) {
        sb_printf(out, "transfer_abort: no incomplete transfer for '%s'; "
                       "nothing to remove.", canon);
        return 1;
    }
    /* Abort is the explicit act that removes a partial transfer's
     * state (F-06.1: "completed by resume or removed by an
     * explicit act"). It removes only the .tether-part sibling,
     * never the destination file itself. */
    sb_printf(out, "transfer_abort: removed the incomplete transfer "
                   "state for %s (partial file deleted; the destination "
                   "file was not touched).", canon);
    return 0;
}

/* ---------------- transfer_status ---------------- */

static int tool_status(TetherConfig *cfg, const char *origin,
                       const Json *args, StrBuf *out,
                       char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_or_explain(cfg, args, "transfer_status", out, canon,
                            sizeof canon, summary, summary_len))
        return 1;
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "transfer_status %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (summary)
        snprintf(summary, summary_len, "transfer_status %s", canon);

    XferSlot *s = slot_by_canon(canon);
    if (s && s->complete) {
        sb_printf(out, "state: complete\npath: %s\nsize: %lld\nsha256: %s",
                  canon, s->size, s->sha256);
        return 0;
    }
    if (s) {
        sb_printf(out,
                  "transfer_id: %s\nstate: incomplete%s\npath: %s\n"
                  "size: %lld\nchunks: %lld\nreceived_chunks: %lld\n"
                  "sha256: %s",
                  s->id, s->verify_failed ? " (verification failed)" : "",
                  canon, s->size, s->chunk_count, s->received, s->sha256);
        return 0;
    }
    char part[TETHER_PATH_MAX + 32];
    part_path_for(canon, part, sizeof part);
    long long on_disk = file_size_of(part);
    if (on_disk >= 0) {
        sb_printf(out, "state: incomplete (no live session; a partial "
                       "file of %lld bytes is on disk)\npath: %s\n"
                       "Resume with transfer_begin under the same "
                       "manifest, or remove it with transfer_abort.",
                  on_disk, canon);
        return 0;
    }
    sb_printf(out, "state: none\npath: %s\nNo transfer is in progress "
                   "for this path.", canon);
    return 0;
}

/* ---------------- base64 ---------------- */

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t tether_b64_encoded_len(size_t n) { return ((n + 2) / 3) * 4; }

void tether_b64_encode(const unsigned char *data, size_t n, char *out) {
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned int a = data[i];
        unsigned int b = (i + 1 < n) ? data[i + 1] : 0;
        unsigned int c = (i + 2 < n) ? data[i + 2] : 0;
        out[o++] = B64[a >> 2];
        out[o++] = B64[((a & 3) << 4) | (b >> 4)];
        out[o++] = (i + 1 < n) ? B64[((b & 15) << 2) | (c >> 6)] : '=';
        out[o++] = (i + 2 < n) ? B64[c & 63] : '=';
        i += 3;
    }
    out[o] = '\0';
}

static int b64_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

long tether_b64_decode(const char *text, unsigned char *out, size_t out_cap) {
    size_t len = strlen(text);
    if (len % 4 != 0) return -1;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 4) {
        int pad = 0;
        if (text[i + 3] == '=') pad++;
        if (text[i + 2] == '=') pad++;
        int v0 = b64_value(text[i]);
        int v1 = b64_value(text[i + 1]);
        int v2 = pad == 2 ? 0 : b64_value(text[i + 2]);
        int v3 = pad >= 1 ? 0 : b64_value(text[i + 3]);
        if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) return -1;
        unsigned int triple = ((unsigned int)v0 << 18) |
                              ((unsigned int)v1 << 12) |
                              ((unsigned int)v2 << 6) | (unsigned int)v3;
        if (o + 1 > out_cap) return -1;
        out[o++] = (unsigned char)(triple >> 16);
        if (pad < 2) {
            if (o + 1 > out_cap) return -1;
            out[o++] = (unsigned char)(triple >> 8);
        }
        if (pad < 1) {
            if (o + 1 > out_cap) return -1;
            out[o++] = (unsigned char)triple;
        }
    }
    return (long)o;
}

/* ---------------- registration + dispatch ---------------- */

const char TETHER_TRANSFER_TOOLS_JSON[] =
    "["
    "{\"name\":\"transfer_begin\","
    "\"description\":\"Begin (or resume) a managed file transfer to a path inside one of the configured file roots: declares the manifest (total size and whole-file SHA-256). Bytes land in a temporary sibling and the destination becomes visible only whole, at a verified transfer_finish. Governed by the permission model (gate subject 'transfer_begin <path> (<n> bytes)') and confined to the file_root entries in tether.conf.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Destination path, inside a configured file root.\"},"
    "\"size\":{\"type\":\"number\",\"description\":\"Total size in bytes (max 512 MiB).\"},"
    "\"sha256\":{\"type\":\"string\",\"description\":\"Whole-file SHA-256, 64 lowercase hex characters.\"},"
    "\"chunk_size\":{\"type\":\"number\",\"description\":\"Chunk size in bytes (default 65536, range 1024..262144).\"}"
    "},\"required\":[\"path\",\"size\",\"sha256\"]}},"
    "{\"name\":\"transfer_chunk\","
    "\"description\":\"Send one chunk of an open transfer: base64 data plus the chunk's own SHA-256. A chunk that fails its hash check is rejected and nothing is written. Governed by the permission model (gate subject 'transfer_chunk <path> chunk <index>') and confined to the file roots.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Destination path given to transfer_begin.\"},"
    "\"index\":{\"type\":\"number\",\"description\":\"Zero-based chunk index.\"},"
    "\"sha256\":{\"type\":\"string\",\"description\":\"SHA-256 of the raw chunk bytes, 64 lowercase hex characters.\"},"
    "\"data\":{\"type\":\"string\",\"description\":\"The chunk bytes, base64 encoded.\"}"
    "},\"required\":[\"path\",\"index\",\"sha256\",\"data\"]}},"
    "{\"name\":\"transfer_finish\","
    "\"description\":\"Finish an open transfer: verifies the received size and whole-file SHA-256 against the manifest, then renames the partial file over the destination. An unverified hash is a failed transfer: the destination is not created and the partial state stays incomplete. Governed by the permission model (gate subject 'transfer_finish <path>').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Destination path given to transfer_begin.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"transfer_abort\","
    "\"description\":\"Abort an open transfer and remove its incomplete state (the partial sibling file only; the destination file is never touched). The explicit act that removes a partial transfer. Governed by the permission model (gate subject 'transfer_abort <path>').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Destination path given to transfer_begin.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"transfer_status\","
    "\"description\":\"Report a transfer's state for a destination path: none, incomplete (with chunk counts), incomplete after a failed verification, or complete. Governed by the permission model (gate subject 'transfer_status <path>').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Destination path to report on.\"}"
    "},\"required\":[\"path\"]}}"
    "]";

int tether_transfer_register(void) { return 5; }

int tether_transfer_tool_call(TetherConfig *cfg, const char *origin,
                              const char *name, const Json *args,
                              StrBuf *out,
                              char *summary, size_t summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;
    if (strcmp(name, "transfer_begin") == 0)
        return tool_begin(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "transfer_chunk") == 0)
        return tool_chunk(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "transfer_finish") == 0)
        return tool_finish(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "transfer_abort") == 0)
        return tool_abort(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "transfer_status") == 0)
        return tool_status(cfg, origin, args, out, summary, summary_len);
    return -1;
}
