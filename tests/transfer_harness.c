/* transfer_harness.c - Phase 4 F-06 bench harness server (bench
 * tooling; not part of the product).
 *
 * Why this exists: server/tools.c is the coordinator's file at
 * integration time, so this crew does not wire the transfer tools
 * into the product server binary. To bench-verify the F-06.2
 * client end to end over real TCP anyway, this harness links the
 * REAL listener.c and dispatch.c (the loopback test hook
 * MUSE_TETHER_LISTEN_ADDR, the real tether/auth handshake, the
 * real gate and journal via core.c) and supplies the two symbols
 * dispatch.c needs from tools.c: TETHER_TOOLS_JSON and
 * tether_tool_call. Its tether_tool_call routes the five transfer
 * names to server/transfer.c and answers -1 (unknown tool) for
 * everything else... exactly the delegation the coordinator's
 * tools.c snippet performs at integration (see
 * docs/integration-phase4-transfer.md). Everything on the wire is
 * the product code path except that one routing shim.
 *
 * The harness serves until killed. Config comes from
 * MUSE_TETHER_HOME exactly as for the real server. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../server/core.h"
#include "../server/json.h"
#include "../server/listener.h"
#include "../server/transfer.h"

/* The tools/list symbol dispatch.c links against (tools.h
 * declares it extern const char[]). The harness serves a minimal
 * array naming the five transfer tools; tools/list is not
 * exercised by the transfer smoke, and at integration the real
 * list is TETHER_TOOLS_JSON merged with
 * TETHER_TRANSFER_TOOLS_JSON per the integration note. */
const char TETHER_TOOLS_JSON[] =
    "[{\"name\":\"transfer_begin\"},{\"name\":\"transfer_chunk\"},"
    "{\"name\":\"transfer_finish\"},{\"name\":\"transfer_abort\"},"
    "{\"name\":\"transfer_status\"}]";

int tether_tool_call(TetherConfig *cfg, const char *origin,
                     const char *name, const Json *args,
                     StrBuf *text_out, StrBuf *content_out,
                     char *summary, size_t summary_len,
                     char *result_summary, size_t result_summary_len) {
    (void)content_out;
    int rc = tether_transfer_tool_call(cfg, origin, name, args, text_out,
                                       summary, summary_len);
    /* Mirror tools.c: transfer result texts are audited fact
     * lines, safe as the journal's result summary. */
    if (rc != -1 && result_summary && result_summary_len)
        tether_oneline(result_summary, result_summary_len,
                       text_out->buf ? text_out->buf : "", 200);
    return rc;
}

int main(void) {
    static TetherConfig cfg;
    if (!tether_config_load(&cfg)) return 1;
    tether_journal(&cfg, "server", "start",
                   "transfer harness (bench test server)");
    if (!tether_listener_start(&cfg)) {
        fprintf(stderr, "transfer_harness: listener did not start "
                        "(see the journal)\n");
        return 1;
    }
    for (;;) sleep(60);
    return 0;
}
