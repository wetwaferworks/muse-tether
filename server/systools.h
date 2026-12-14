/* systools.h - Muse Tether window, process, and clipboard tools
 * (Phase 4, docs/OPENBOT-FEATURE-MAP.md F-09 and F-10).
 *
 * list_windows, list_processes, and process_control give the
 * operator a structured, gated view of what is running instead of
 * free-form shell text grants cannot match precisely. Every
 * process_control action class is its own gate subject:
 *   process_start <path>
 *   process_focus <pid>
 *   process_stop <pid>
 * Process termination is never folded into a broader grant.
 *
 * clipboard_read and clipboard_write are gated like file access.
 * Clipboard content is never journaled: summaries and result text
 * carry only the fact and size of a transfer; the read content
 * itself travels only in the result's content channel.
 *
 * Windows carries the real implementations (EnumWindows,
 * toolhelp, process and clipboard APIs). On a machine without a
 * Windows desktop every tool here answers honestly that it is
 * unavailable, after the gate, never with fabricated data. */
#ifndef MUSE_TETHER_SYSTOOLS_H
#define MUSE_TETHER_SYSTOOLS_H

#include "core.h"
#include "json.h"

/* Each returns the tether_tool_call contract: 0 success, 1 error.
 * origin is the connection the call arrived on. */
int tether_tool_list_windows(TetherConfig *cfg, const char *origin,
                             StrBuf *out, char *summary, size_t summary_len);
int tether_tool_list_processes(TetherConfig *cfg, const char *origin,
                               StrBuf *out, char *summary, size_t summary_len);
int tether_tool_process_control(TetherConfig *cfg, const char *origin,
                                const Json *args, StrBuf *out,
                                char *summary, size_t summary_len);
int tether_tool_clipboard_read(TetherConfig *cfg, const char *origin,
                               StrBuf *text_out, StrBuf *content_out,
                               char *summary, size_t summary_len);
int tether_tool_clipboard_write(TetherConfig *cfg, const char *origin,
                                const Json *args, StrBuf *out,
                                char *summary, size_t summary_len);

#endif /* MUSE_TETHER_SYSTOOLS_H */
