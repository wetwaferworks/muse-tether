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

int main(int argc, char **argv) {
    if (!tether_config_load(&g_cfg)) return 1;
    /* The Carl allow-all gate's local action (2026-12-23):
     * `tether-server carl-gate open|close|status`. This is the
     * ONLY way the gate opens: a deliberate act in a local shell
     * on this machine. It is not a tool, no MCP client can reach
     * it, and the state it writes is read fresh by every
     * permission check, so `close` takes effect on the next
     * call, mid-session. Open and close are journaled. */
    if (argc >= 2 && strcmp(argv[1], "carl-gate") == 0) {
        const char *what = argc >= 3 ? argv[2] : "status";
        if (strcmp(what, "open") == 0 || strcmp(what, "close") == 0) {
            int open = strcmp(what, "open") == 0;
            if (!tether_carl_gate_set(&g_cfg, open)) {
                fprintf(stderr, "carl-gate: could not write %s\n",
                        g_cfg.carl_gate_path);
                return 1;
            }
            printf("carl-gate: %s\n", open ? "open" : "closed");
            return 0;
        }
        if (strcmp(what, "status") == 0) {
            char text[512];
            tether_gate_status_text(&g_cfg, text, sizeof text);
            fputs(text, stdout);
            return 0;
        }
        fprintf(stderr,
                "usage: tether-server carl-gate open|close|status\n");
        return 2;
    }
    {
        char start[256];
        snprintf(start, sizeof start,
                 "muse-tether 0.2.0 stdio transport; carl-gate %s",
                 tether_carl_gate_open(&g_cfg) ? "open" : "closed");
        tether_journal(&g_cfg, "server", "start", start);
    }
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
