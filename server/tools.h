/* tools.h - the Muse Tether v1 tool surface. */
#ifndef MUSE_TETHER_TOOLS_H
#define MUSE_TETHER_TOOLS_H

#include "core.h"
#include "json.h"

/* The tools/list result fragment: a JSON array of tool objects. */
extern const char TETHER_TOOLS_JSON[];

/* Run one tool. Appends the human-readable result text to text_out and
 * a one-line summary of the arguments to summary. Returns 1 when the
 * tool result is an error (MCP isError), 0 on success, -1 when the
 * tool name is unknown. */
int tether_tool_call(TetherConfig *cfg, const char *name, const Json *args,
                     StrBuf *text_out, char *summary, size_t summary_len);

#endif /* MUSE_TETHER_TOOLS_H */
