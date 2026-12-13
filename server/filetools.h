/* filetools.h - Muse Tether file and build tools (Phase 2,
 * docs/PHASE2.md section 3.1 and 3.2).
 *
 * list_dir, read_file, and write_file are confined to the
 * configured file roots (tether_confine_path) and gated by the
 * permission model with per-tool subjects; run_build runs only
 * the named builds from the owner's config table. There is no
 * delete operation anywhere in this suite. */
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

#endif /* MUSE_TETHER_FILETOOLS_H */
