/* tools.h - the Muse Tether tool surface.
 *
 * Phase 2 (docs/PHASE2.md section 2.2): the call carries the
 * connection origin and an optional content channel. When a tool
 * fills content_out it must contain a complete JSON array used
 * verbatim as the result's "content" (capture_screen's image
 * item); when it stays empty the dispatcher wraps text_out as the
 * single text content item, as in Phase 1. */
#ifndef MUSE_TETHER_TOOLS_H
#define MUSE_TETHER_TOOLS_H

#include "core.h"
#include "json.h"

/* The tools/list result fragment: a JSON array of tool objects. */
extern const char TETHER_TOOLS_JSON[];

/* Run one tool. Appends the human-readable result text to text_out
 * and a one-line summary of the arguments to summary. origin is
 * the connection the call arrived on ("stdio" / "tailnet").
 *
 * result_summary receives the tool layer's own one-line summary
 * OF THE RESULT, and it is the only result text the dispatcher
 * may journal (code review 2026-12-13, Finding 1): dispatch never
 * journals result text generically. A tool whose result text can
 * carry payload content (file contents, command or build output,
 * journal text) supplies fact and size only here; a tool whose
 * result text is a designed fact line may mirror it. When a tool
 * supplies nothing, dispatch journals a bare byte count.
 *
 * Returns 1 when the tool result is an error (MCP isError), 0 on
 * success, -1 when the tool name is unknown. */
int tether_tool_call(TetherConfig *cfg, const char *origin,
                     const char *name, const Json *args,
                     StrBuf *text_out, StrBuf *content_out,
                     char *summary, size_t summary_len,
                     char *result_summary, size_t result_summary_len);

#endif /* MUSE_TETHER_TOOLS_H */
