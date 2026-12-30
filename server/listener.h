/* listener.h - Muse Tether tailnet listener (Phase 2,
 * docs/PHASE2.md section 4). The listener speaks the same
 * newline-delimited JSON-RPC as stdio, over a TCP socket bound
 * only to the machine's Tailscale interface address, behind a
 * pairing-token handshake, driving the shared dispatch with
 * origin "tailnet". */
#ifndef MUSE_TETHER_LISTENER_H
#define MUSE_TETHER_LISTENER_H

#include "core.h"

/* Start the listener if cfg enables it. Returns 1 when listening,
 * 0 when disabled or refused (not enabled, no pairing token, no
 * Tailscale address); the reason is journaled. Never binds
 * 0.0.0.0. */
int tether_listener_start(TetherConfig *cfg);

/* Stop the listener thread and close the socket. Safe to call
 * when never started. */
void tether_listener_stop(void);

/* One status line for machine_status, four honest states:
 * "off"; "listening <addr>:<port>" (no peer); "connected
 * <peer> (awaiting auth)" (peer present, not authenticated);
 * "fully connected <peer>" (authenticated and serving). */
void tether_listener_status(char *out, size_t out_len);

#endif /* MUSE_TETHER_LISTENER_H */
