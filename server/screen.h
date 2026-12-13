/* screen.h - Muse Tether screenshot tool (Phase 2,
 * docs/PHASE2.md section 3.3).
 *
 * capture_screen captures the workstation desktop and returns it
 * as MCP image content. It is gated like every other tool. On a
 * machine with no desktop session it answers honestly that it is
 * unavailable; it never fabricates pixels. */
#ifndef MUSE_TETHER_SCREEN_H
#define MUSE_TETHER_SCREEN_H

#include "core.h"
#include "json.h"

/* Run capture_screen. On success content_out holds the complete
 * JSON content array (text item first, then the image item) and
 * text_out mirrors the text item. summary receives "via <origin>".
 * Returns 0 on success, 1 on error. */
int tether_tool_capture_screen(TetherConfig *cfg, const char *origin,
                               StrBuf *text_out, StrBuf *content_out,
                               char *summary, size_t summary_len);

#endif /* MUSE_TETHER_SCREEN_H */
