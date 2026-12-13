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
 * Returns 1 when the tool result is an error (MCP isError), 0 on
 * success, -1 when the tool name is unknown. */
int tether_tool_call(TetherConfig *cfg, const char *origin,
                     const char *name, const Json *args,
                     StrBuf *text_out, StrBuf *content_out,
                     char *summary, size_t summary_len);

#endif /* MUSE_TETHER_TOOLS_H */
