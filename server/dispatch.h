/* dispatch.h - Muse Tether JSON-RPC dispatch, shared by every
 * transport (stdio today, the tailnet listener behind the same
 * dispatch). Extracted from main.c in Phase 2 (docs/PHASE2.md
 * section 2.1) so both transports share one dispatch, one
 * permission gate, and one journal. */
#ifndef MUSE_TETHER_DISPATCH_H
#define MUSE_TETHER_DISPATCH_H

#include "core.h"

/* Maximum length of one JSON-RPC request line, in bytes, on any
 * transport. A longer line is consumed to its newline, answered
 * with a clean JSON-RPC error, and never parsed or dispatched
 * (code review 2026-12-13, Finding 2). The pattern is chatd's
 * CHATD_LINE_MAX (server/chatd.h), applied to the MCP readers in
 * main.c and listener.c, which previously grew without bound. */
#define TETHER_LINE_MAX (1024 * 1024) /* 1 MiB */

/* Response sink: called once per response line (no trailing
 * newline in `line`; the sink adds its transport's framing). */
typedef void (*TetherEmitFn)(void *ctx, const char *line);

/* Handle one JSON-RPC line received over a connection. origin is
 * "stdio" or "tailnet". Emits at most one response through emit.
 * Returns 1 when the connection (for stdio: the server) should
 * close: the exit method was received, or the kill switch is
 * engaged. The kill switch is checked here so every transport
 * honors it identically. Tool calls are journaled here; for a
 * non-stdio origin the journaled args summary is prefixed with
 * "[<origin>] ". */
int tether_dispatch_line(TetherConfig *cfg, const char *origin,
                         const char *line, TetherEmitFn emit,
                         void *emit_ctx);

#endif /* MUSE_TETHER_DISPATCH_H */
