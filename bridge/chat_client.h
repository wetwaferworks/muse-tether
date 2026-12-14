/* chat_client.h - Leg B: the bridge's client of the chat
 * rendezvous (docs/CHAT-SPAN.md sections 2.2, 3.3, 3.4).
 * chat/auth first line with the chat token, chat/hello after
 * auth, 20 s heartbeat with three missed pongs declaring the leg
 * down. The frame pump itself lives in main.c, which owns turn
 * serialization; this module owns the connection. */
#ifndef TETHER_BRIDGE_CHAT_CLIENT_H
#define TETHER_BRIDGE_CHAT_CLIENT_H

#include "config.h"
#include "toolproto.h"

typedef struct {
    int fd;
    LineReader lr;
    int up;
    int auth_refused;
    long last_rx_ms;      /* last frame received */
    long last_ping_ms;    /* last chat/ping sent */
    int missed_pongs;     /* pings sent since last pong/frame */
} ChatLeg;

void chat_leg_init(ChatLeg *leg);
void chat_leg_close(ChatLeg *leg);
/* Connect + chat/auth. Returns 1 when authenticated (the caller
 * then sends chat/hello); 0 with a plain reason in err otherwise
 * (auth refusal sets leg->auth_refused; the token is never in the
 * reason). */
int chat_leg_connect(ChatLeg *leg, const BridgeConfig *cfg, int first_attempt,
                     char *err, size_t err_len);
/* Send one frame line (no trailing newline in `line`). */
int chat_leg_send(ChatLeg *leg, const char *line);

#endif
