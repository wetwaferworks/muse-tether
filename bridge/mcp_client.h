/* mcp_client.h - Leg C: the bridge's client of the workstation
 * tether server (docs/CHAT-SPAN.md sections 2.1, 5.6).
 * tether/auth first line, MCP initialize, tools/list cached,
 * tools/call relayed with origin "tailnet" semantics (the relay
 * IS a tailnet connection; the server cannot tell a driver
 * asked). No grant caching, no retry-on-refusal: a refusal is a
 * result. */
#ifndef TETHER_BRIDGE_MCP_CLIENT_H
#define TETHER_BRIDGE_MCP_CLIENT_H

#include "config.h"
#include "toolproto.h"

#define MCP_MAX_TOOLS 32

typedef struct {
    int fd;
    LineReader lr;
    int up;
    int auth_refused;
    long next_id;
    char tool_names[MCP_MAX_TOOLS][64];
    int tool_count;
    char *tools_json; /* the raw tools array from tools/list */
} McpLeg;

typedef struct {
    int is_error;
    int leg_down;     /* the call could not be relayed: Leg C is down */
    char *text;       /* malloc'd result text (full, uncapped) */
    char *image_name; /* malloc'd or NULL (capture_screen carriage) */
    char *image_mime;
    char *image_data; /* base64 */
} McpCallResult;

void mcp_leg_init(McpLeg *leg);
void mcp_leg_close(McpLeg *leg);
/* Connect + auth + initialize + tools/list. On success leg->up=1.
 * Returns 1 on success; 0 with a plain reason in err otherwise
 * (auth refusal sets leg->auth_refused). */
int mcp_leg_connect(McpLeg *leg, const BridgeConfig *cfg, int first_attempt,
                    char *err, size_t err_len);
/* Relay one tools/call. Unknown-to-the-server and gate refusals
 * come back as is_error results. A transport failure marks the
 * leg down and returns leg_down=1 with no fabricated text. */
McpCallResult mcp_call(McpLeg *leg, const char *tool, const char *args_json);
void mcp_call_result_free(McpCallResult *r);
/* 1 when the leg answers a machine_status probe. */
int mcp_probe(McpLeg *leg);

#endif
