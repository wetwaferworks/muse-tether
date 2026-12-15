/* filetools.h - Muse Tether file and build tools (Phase 2,
 * docs/PHASE2.md section 3.1 and 3.2).
 *
 * list_dir, read_file, and write_file are confined to the
 * configured file roots (tether_confine_path) and gated by the
 * permission model with per-tool subjects; run_build runs only
 * the named builds from the owner's config table. There is no
 * delete operation anywhere in this suite.
 *
 * The Operator's Toolkit wave (Scout crew) adds the eight file
 * senses below. They follow the same discipline exactly:
 * confine first, gate second (path subjects), then act, all
 * inside the configured file roots, all results hard-capped
 * with the cap stated in the output when it cuts. There is
 * still no delete operation: move_file's cross-volume fallback
 * removes the original only after a verified copy, as the
 * second half of the move itself. */
#ifndef MUSE_TETHER_FILETOOLS_H
#define MUSE_TETHER_FILETOOLS_H

#include "core.h"
#include "json.h"

/* Each returns the tether_tool_call contract: 0 success, 1 error.
 * summary receives the one-line journal summary (canonical path
 * for list/read, path + byte count for write, "run_build <name>"
 * for builds). origin is the connection the call arrived on. */
int tether_tool_list_dir(TetherConfig *cfg, const char *origin,
                         const Json *args, StrBuf *out,
                         char *summary, size_t summary_len);
int tether_tool_read_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len);
int tether_tool_write_file(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len);
int tether_tool_run_build(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len);

/* ---------- the file senses (Operator's Toolkit wave) ----------
 *
 *   search_files {path, query, glob?, case_sensitive?}
 *     Substring (default) or glob-pattern search over the text
 *     files under a directory. Returns path:line: excerpt hits.
 *     Caps: 2000 files scanned, 100 hits, 160 chars per excerpt,
 *     1 MiB per file scanned; binary and oversize files are
 *     skipped and counted in the output.
 *   find_files {path, pattern?, case_sensitive?}
 *     Name-glob search over a tree. Returns matching paths with
 *     sizes. Caps: 20000 entries visited, 500 matches.
 *   tail_file {path, lines?, from_line?}
 *     The last N lines of a file (default 50, max 500), read
 *     from the end; or, with from_line, up to N lines starting
 *     at that 1-based line, streamed forward. Lines are shown
 *     to at most 2048 chars each, marked when truncated.
 *   file_hash {path}
 *     Streamed SHA-256 of a file of any size (sha256.c).
 *   file_info {path}
 *     Size, modified time (UTC), type, and the file root the
 *     path lies inside.
 *   copy_file {path, destination, overwrite?}
 *   move_file {path, destination, overwrite?}
 *     Both endpoints confined. An existing destination is
 *     refused unless overwrite is true. Copies land whole via a
 *     staging sibling and a rename (the write_file discipline).
 *     A cross-volume move falls back to copy-then-remove-
 *     original, inside the roots only, and says so.
 *   make_dir {path, parents?}
 *     Create one directory, or the whole chain with parents.
 *
 * Wiring: this header deliberately does NOT edit server/tools.c.
 * tether_file_register() and TETHER_FILE_TOOLS_JSON are the
 * registration surface for these eight tools only (list_dir,
 * read_file, write_file predate the fragment pattern and stay
 * in tools.c's own table); docs/integration-phase5-file-senses.md
 * carries the exact tools.c and dispatch.c snippets. */
int tether_tool_search_files(TetherConfig *cfg, const char *origin,
                             const Json *args, StrBuf *out,
                             char *summary, size_t summary_len);
int tether_tool_find_files(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len);
int tether_tool_tail_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len);
int tether_tool_file_hash(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len);
int tether_tool_file_info(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len);
int tether_tool_copy_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len);
int tether_tool_move_file(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len);
int tether_tool_make_dir(TetherConfig *cfg, const char *origin,
                         const Json *args, StrBuf *out,
                         char *summary, size_t summary_len);

/* Registration entry point for the coordinator's tools.c wiring.
 * Returns the number of file-sense tools (8). */
int tether_file_register(void);

/* The tools/list fragment for the eight file-sense tools: a
 * JSON array (same shape as TETHER_TOOLS_JSON). */
extern const char TETHER_FILE_TOOLS_JSON[];

/* Run one file-sense tool by name. Same contract as
 * tether_tool_call: 0 success, 1 error, -1 when the name is not
 * a file-sense tool. summary receives the one-line journal
 * summary (canonical paths and counts; never file content). */
int tether_file_tool_call(TetherConfig *cfg, const char *origin,
                          const char *name, const Json *args,
                          StrBuf *out,
                          char *summary, size_t summary_len);

/* ---------- pure helpers (natively unit-tested) ---------- */

/* Glob match: '*' matches any run (including empty), '?' one
 * char. full=1 anchors both ends; full=0 succeeds when the
 * pattern matches a prefix of text. ci=1 folds case. */
int tether_glob_match(const char *pattern, const char *text,
                      int full, int ci);

/* 1 when needle occurs in haystack (ci=1 folds case). An empty
 * needle never matches. */
int tether_text_contains(const char *haystack, const char *needle,
                         int ci);

#endif /* MUSE_TETHER_FILETOOLS_H */
