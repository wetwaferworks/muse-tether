/* listener.c - FOUNDATION STUB. The Phase 2 foundation lands the
 * API (listener.h) and the main.c wiring so the tree stays whole;
 * Crew L replaces this file with the real listener
 * (docs/PHASE2.md section 4). Until then the listener is honestly
 * off: start refuses (and journals why when it was requested) and
 * status reports "off". */
#include "listener.h"

#include <stdio.h>
#include <string.h>

int tether_listener_start(TetherConfig *cfg) {
    if (cfg && cfg->listen_enabled) {
        tether_journal(cfg, "listener", "start requested",
                       "listener not built in this build; staying off");
    }
    return 0;
}

void tether_listener_stop(void) {
}

void tether_listener_status(char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    snprintf(out, out_len, "off");
}
