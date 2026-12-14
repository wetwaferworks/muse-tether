/* chatd.h - Muse Tether chat rendezvous (Phase 3,
 * docs/CHAT-SPAN.md sections 2, 3.2 to 3.4, 3.7, 6).
 *
 * tether-chatd is a small pure-C executable spawned by the app
 * over stdio pipes (Leg A). It dispatches nothing and has no
 * tool surface. Its jobs: bind the tailnet chat listener
 * (Leg B, default port 8738), authenticate one bridge
 * connection via the chat/auth first line, relay chat/1 frames
 * between Leg A and Leg B unchanged, inject chat/status frames
 * toward the app on every Leg B state change and on a
 * chat/hello request, send chat/peer frames to the bridge on
 * Leg A attach/detach, answer chat/ping with chat/pong, honor
 * the tether.stop kill switch, and exit when the app closes
 * its stdio.
 *
 * chatd never synthesizes chat/done or any endpoint reply
 * (section 3.7). The chat pairing token never appears in any
 * journal line, status, or error.
 */
#ifndef MUSE_TETHER_CHATD_H
#define MUSE_TETHER_CHATD_H

#include <stddef.h>

#include "core.h"

#define CHATD_DEFAULT_PORT 8738
#define CHATD_TOKEN_MAX 256
#define CHATD_LINE_MAX (1024 * 1024) /* 1 MiB, section 3.1 */

/* Bridge (Leg B) states, as carried in chat/status. */
#define CHATD_BRIDGE_WAITING "waiting"
#define CHATD_BRIDGE_CONNECTED "connected"
#define CHATD_BRIDGE_AUTH_REFUSED "auth_refused"
#define CHATD_BRIDGE_GONE "gone"

/* Sink for one complete output frame (no trailing newline). */
typedef void (*ChatdEmit)(void *ctx, const char *line);

typedef struct {
    TetherConfig cfg; /* data_dir, journal_path, stop_path */
    char token_path[TETHER_PATH_MAX]; /* <data_dir>/chat-token.txt */
    char expected_token[CHATD_TOKEN_MAX]; /* never journaled */
    int has_token;
    int chat_port;
    char remote_host[64]; /* from chat/config; consistency only */
    int configured;       /* a chat/config frame was handled */

    /* Leg B state, mirrored into chat/status. */
    char bridge[24]; /* waiting|connected|auth_refused|gone */
    char endpoint_id[128];
    int driver_configured;
    char driver_mode[16];  /* from the bridge's chat/hello */
    char driver_class[16]; /* from the bridge's chat/hello */
    long tools_count;      /* from the bridge's chat/hello; -1 = not said */
    char tools_leg[16]; /* up|down|auth */
    char detail[256];

    int leg_b_authenticated; /* frames relay only while 1 */
    int app_present;         /* Leg A attached */
} Chatd;

/* Initialize state for a data directory. Loads no token yet.
 * journal_path is <data_dir>/tether.journal and stop_path is
 * <data_dir>/tether.stop, the server house files. */
void chatd_init(Chatd *d, const char *data_dir);

/* Initialize from an already-loaded server config (chatd_main). */
void chatd_init_from_config(Chatd *d, const TetherConfig *cfg);

/* Load the expected chat token from chat-token.txt (one line).
 * Returns 1 when a non-empty token is present. */
int chatd_load_token(Chatd *d);

/* Persist a token (from chat/config) to chat-token.txt and make
 * it the expected token. The value is never journaled. Returns 1
 * on success. */
int chatd_persist_token(Chatd *d, const char *token);

/* 1 when a listener may start: a chat token is configured and
 * the port is in range. No listener starts without a token. */
int chatd_can_listen(const Chatd *d);

/* Constant-time token comparison (listener.c discipline). */
int chatd_token_equal(const char *attempt, const char *expected);

/* Handle one Leg A (app, stdio) line. chat/config and the app's
 * chat/hello are consumed here; chat/ping is answered on Leg A;
 * every other known frame is relayed unchanged to Leg B only
 * while Leg B is authenticated. Errors go back on Leg A.
 * Returns 1 when the line was relayed to Leg B. */
int chatd_handle_app_line(Chatd *d, const char *line,
                          ChatdEmit emit_app, void *app_ctx,
                          ChatdEmit emit_bridge, void *bridge_ctx);

/* Authenticate the first line of a Leg B connection. Emits the
 * chat/auth_result frame to the bridge. On success the bridge
 * state becomes connected-pending-hello and, when the app is
 * present, a chat/peer frame follows the result. On any failure
 * (bad frame, wrong type, wrong token) the failure is journaled
 * without any token value, the state becomes auth_refused, a
 * chat/status is emitted to the app, and 0 is returned: the
 * caller drops the connection. */
int chatd_authenticate_bridge_line(Chatd *d, const char *line,
                                   ChatdEmit emit_app, void *app_ctx,
                                   ChatdEmit emit_bridge,
                                   void *bridge_ctx);

/* Handle one post-auth Leg B line. chat/hello updates the
 * status fields and injects chat/status to the app; chat/ping
 * is answered on Leg B; every other known frame is relayed
 * unchanged to Leg A. chat/status from the bridge is never
 * relayed. Returns 1 when the line was relayed to Leg A. */
int chatd_handle_bridge_line(Chatd *d, const char *line,
                             ChatdEmit emit_app, void *app_ctx,
                             ChatdEmit emit_bridge, void *bridge_ctx);

/* Leg B dropped (EOF, error, or kill switch). Sets the bridge
 * state to gone, clears authentication, and injects chat/status
 * to the app. chatd synthesizes nothing else: in particular no
 * chat/done (section 3.7). */
void chatd_bridge_disconnected(Chatd *d, ChatdEmit emit_app,
                               void *app_ctx);

/* Kill switch, frame-boundary check for the Leg B serve loop:
 * when tether.stop exists and a bridge is connected, the bridge
 * is closed (via chatd_bridge_disconnected) and 1 is returned.
 * While the switch is engaged new Leg B connections are also
 * refused by chatd_run. */
int chatd_check_kill_switch(Chatd *d, ChatdEmit emit_app,
                            void *app_ctx);
int chatd_kill_switch_engaged(const Chatd *d);

/* Build the current chat/status frame (no newline) into out. */
void chatd_build_status(const Chatd *d, char *out, size_t out_len);

/* Build a chat/peer frame: app_state is "present" or "gone". */
void chatd_build_peer(const char *app_state, char *out, size_t out_len);

/* Resolve the Leg B bind address. The environment hook
 * MUSE_TETHER_CHATD_ADDR, when set, wins and *used_hook is set
 * (its use is journaled by the caller); otherwise the machine's
 * runtime-found 100.64.0.0/10 address is used, checked against
 * a configured remote_host when one was supplied. 0.0.0.0 and
 * non-tailnet non-hook addresses are refused. Returns 1 and a
 * dotted quad in out on success; on failure out holds a plain
 * reason for the journal/status detail. */
int chatd_resolve_bind(Chatd *d, char *out, size_t out_len,
                       int *used_hook);

/* The full rendezvous: Leg A on stdin/stdout, the Leg B listener
 * started when the first Leg A frame has been seen (chat/config
 * carries the port/token), one bridge at a time. Returns the
 * process exit code. Exits when the app closes its stdio. */
int chatd_run(Chatd *d);

#endif /* MUSE_TETHER_CHATD_H */
