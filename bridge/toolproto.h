/* toolproto.h - Leg E shared machinery (docs/CHAT-SPAN.md
 * section 5.6): buffered line reading, JSON serialization for
 * passthrough, base64, the seed block, and tool-call summaries.
 * Classes btp and mcp both ride these helpers; class plain never
 * parses driver stdout for invocations. */
#ifndef TETHER_BRIDGE_TOOLPROTO_H
#define TETHER_BRIDGE_TOOLPROTO_H

#include <stddef.h>

#include "../server/json.h"
#include "config.h"

/* Buffered line reader over a file descriptor. */
typedef struct {
    int fd;
    char buf[16384];
    size_t start, end;
    int eof;
} LineReader;

void lr_init(LineReader *lr, int fd);
/* Read one line (without the newline; a trailing \r is stripped).
 * timeout_ms bounds the wait for the first byte of this call.
 * Returns a malloc'd line, or NULL with *why set: 0 = EOF,
 * 1 = timeout, 2 = error. Lines over the internal buffer are
 * returned in pieces by successive calls' contract with callers
 * that enforce the 1 MiB wire cap themselves. */
char *lr_read_line(LineReader *lr, int timeout_ms, int *why);
int lr_ready(LineReader *lr); /* buffered bytes or poll-readable */

/* Serialize a parsed Json value back to compact JSON (malloc'd). */
char *tp_json_serialize(const Json *v);

/* Base64 decode (malloc'd, NUL-terminated for convenience;
 * *out_len receives the true byte count). NULL on bad input. */
unsigned char *tp_b64_decode(const char *text, size_t *out_len);
/* Base64 encode (malloc'd). */
char *tp_b64_encode(const unsigned char *data, size_t len);

/* The seed block for a new session (section 5.4): the bridge
 * preamble plus each configured seed file preceded by a plain
 * header line naming it. Malloc'd. */
char *tp_build_seed_block(const BridgeConfig *cfg, const char *session_id, int tools_up);

/* One-line tool summary: "<tool> <subject>", where the subject is
 * the call's command/path/name argument when it has one (never
 * file contents). Mirrors the server journal's summary shape. */
void tp_tool_summary(char *dst, size_t dst_len, const char *tool, const Json *args);

/* 1 when name is in the cached tool list (names: count x 64). */
int tp_tool_known(char (*names)[64], int count, const char *name);

char *tp_strdup(const char *s);
long tp_now_ms(void);

#endif
