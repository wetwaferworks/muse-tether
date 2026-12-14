/* chatd_main.c - Muse Tether chat rendezvous executable
 * (tether-chatd), Phase 3, docs/CHAT-SPAN.md sections 2 and 3.
 *
 * Spawned by the app over stdio pipes (Leg A). Loads the server
 * house configuration for the data directory (journal and kill
 * switch files), loads the expected chat pairing token from
 * <data dir>/chat-token.txt, then runs the rendezvous: the
 * tailnet chat listener (Leg B) and the frame relay live in
 * chatd.c. No listener starts without a chat token; chatd
 * dispatches nothing and synthesizes no endpoint reply.
 */
#include <stdio.h>

#include "chatd.h"
#include "core.h"

static TetherConfig g_cfg;
static Chatd g_chatd;

int main(void) {
    if (!tether_config_load(&g_cfg)) return 1;
    chatd_init_from_config(&g_chatd, &g_cfg);
    /* A token delivered later in chat/config is persisted by
     * chatd.c and takes over from the file value then. */
    chatd_load_token(&g_chatd);
    return chatd_run(&g_chatd);
}
