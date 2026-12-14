/* main.c - Muse Tether server: an MCP server over stdio, plus
 * (Phase 2) the tailnet listener when tether.conf enables it.
 *
 * The transport here is newline-delimited JSON-RPC on stdin/stdout,
 * the standard MCP stdio transport. Request handling lives in
 * dispatch.c (tether_dispatch_line) so the tailnet listener drives
 * the same dispatch, the same permission gate, and the same
 * journal; this file is the stdio adapter plus listener startup.
 *
 * The listener, when enabled, binds the machine's Tailscale
 * interface only: tailnet only, no public listener, no port
 * forwarding (docs/PHASE2.md section 4).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "dispatch.h"
#include "listener.h"

static TetherConfig g_cfg;

/* Portable line reader (getline is not in MSVC's CRT). A line
 * over TETHER_LINE_MAX is consumed to its newline, reported via
 * *too_long, and returned as a capped prefix the caller drops
 * without dispatching (the chatd pattern, server/chatd.c; code
 * review 2026-12-13, Finding 2: this reader previously grew
 * without bound). */
static char *read_line(FILE *in, int *too_long) {
    *too_long = 0;
    size_t cap = 4096, len = 0;
    int overflow = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    int c;
    int any = 0;
    while ((c = fgetc(in)) != EOF) {
        any = 1;
        if (c == '\n') break;
        if (len >= TETHER_LINE_MAX) {
            overflow = 1;
            continue; /* consume to the newline, keep nothing more */
        }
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
    *too_long = overflow;
    return buf;
}

static void emit_stdout(void *ctx, const char *line) {
    (void)ctx;
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

int main(void) {
    if (!tether_config_load(&g_cfg)) return 1;
    tether_journal(&g_cfg, "server", "start",
                   "muse-tether 0.2.0 stdio transport");
    /* Phase 2: the tailnet listener, when configured. A refusal
     * (disabled, no token, no Tailscale address) is journaled by
     * the listener itself and never stops the stdio transport. */
    tether_listener_start(&g_cfg);
    char *line;
    int too_long = 0;
    while ((line = read_line(stdin, &too_long)) != NULL) {
        int done = 0;
        if (too_long) {
            /* Overlong line: already consumed to its newline by
             * the reader. Answer with a clean JSON-RPC error and
             * keep serving (Finding 2). */
            emit_stdout(NULL,
                        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":"
                        "{\"code\":-32600,\"message\":\"request line "
                        "exceeds the 1 MiB limit; the line was "
                        "discarded\"}}");
            tether_journal(&g_cfg, "server", "line too long",
                           "stdio line discarded, still serving");
        } else if (line[0] != '\0') {
            done = tether_dispatch_line(&g_cfg, "stdio", line,
                                        emit_stdout, NULL);
        }
        free(line);
        if (done) break;
    }
    tether_listener_stop();
    tether_journal(&g_cfg, "server", "stop", "stdio closed or exit requested");
    return 0;
}
