/* input_harness.c - Phase 4 F-01 bench harness server (bench
 * tooling; not part of the product).
 *
 * Why this exists: server/tools.c and server/dispatch.c are the
 * coordinator's files at integration time, so this crew does not
 * wire the input tools into the product server binary. To
 * bench-verify the F-01 tools end to end anyway, this harness
 * links the REAL dispatch.c (the real kill-switch check, the
 * real gate and journal via core.c, the real tools/list splice)
 * and supplies the two symbols dispatch.c needs from tools.c:
 * TETHER_TOOLS_JSON and tether_tool_call. TETHER_TOOLS_JSON is
 * the input fragment itself (single-sourced through
 * TETHER_INPUT_TOOLS_JSON_LITERAL in server/input.h), and
 * tether_tool_call routes the six input names to
 * server/input.c, then the transfer names to server/transfer.c
 * (dispatch.c splices the transfer fragment into tools/list, so
 * its handler must exist), and answers -1 (unknown tool) for
 * everything else... exactly the delegation the coordinator's
 * wiring performs at integration (see
 * docs/integration-phase4-input.md). Everything on the wire is
 * the product code path except that one routing shim.
 *
 * The stdio loop mirrors server/main.c. Config comes from
 * MUSE_TETHER_HOME exactly as for the real server. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/core.h"
#include "../server/dispatch.h"
#include "../server/input.h"
#include "../server/json.h"
#include "../server/transfer.h"

/* The tools/list symbol dispatch.c links against (tools.h
 * declares it extern const char[]). The harness serves the
 * input fragment as the base list; dispatch.c splices the
 * transfer fragment in, as it does for the product server. */
const char TETHER_TOOLS_JSON[] = TETHER_INPUT_TOOLS_JSON_LITERAL;

int tether_tool_call(TetherConfig *cfg, const char *origin,
                     const char *name, const Json *args,
                     StrBuf *text_out, StrBuf *content_out,
                     char *summary, size_t summary_len,
                     char *result_summary, size_t result_summary_len) {
    (void)content_out;
    int rc = tether_input_tool_call(cfg, origin, name, args, text_out,
                                    summary, summary_len);
    if (rc == -1)
        rc = tether_transfer_tool_call(cfg, origin, name, args, text_out,
                                       summary, summary_len);
    /* Mirror tools.c: these families' result texts are audited
     * fact lines, safe as the journal's result summary. */
    if (rc != -1 && result_summary && result_summary_len)
        tether_oneline(result_summary, result_summary_len,
                       text_out->buf ? text_out->buf : "", 200);
    return rc;
}

static void emit_stdout(void *ctx, const char *line) {
    (void)ctx;
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

/* Portable line reader (getline is not in MSVC's CRT); the same
 * shape as server/main.c's. */
static char *read_line(FILE *in) {
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    int c;
    int any = 0;
    while ((c = fgetc(in)) != EOF) {
        any = 1;
        if (c == '\n') break;
        if (len + 2 > cap) {
            cap *= 2;
            char *next = (char *)realloc(buf, cap);
            if (!next) { free(buf); return NULL; }
            buf = next;
        }
        buf[len++] = (char)c;
    }
    if (!any && len == 0) {
        free(buf);
        return NULL;
    }
    if (len && buf[len - 1] == '\r') len--;
    buf[len] = '\0';
    return buf;
}

int main(void) {
    static TetherConfig cfg;
    if (!tether_config_load(&cfg)) return 1;
    if (tether_input_register() != 6) return 1;
    tether_journal(&cfg, "server", "start",
                   "input harness (bench test server)");
    char *line;
    while ((line = read_line(stdin)) != NULL) {
        int done = 0;
        if (line[0] != '\0')
            done = tether_dispatch_line(&cfg, "stdio", line,
                                        emit_stdout, NULL);
        free(line);
        if (done) break;
    }
    return 0;
}
