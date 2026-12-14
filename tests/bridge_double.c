/* bridge_double.c - a pure-C bench double that plays the
 * bridge's Leg B side against a real tether-chatd, for the app
 * crew's loopback harness (docs/CHAT-SPAN.md section 7.1 step 2).
 * Bench tooling, not part of the product. It is not a bridge and
 * not a Muse: every reply it sends is scripted test data and
 * says so.
 *
 * Usage: bridge_double <host> <port>
 * Configuration is by environment, so one binary serves every
 * harness scenario:
 *   BRIDGE_DOUBLE_TOKEN           chat token to present
 *                                 (default "loopback-chat-token")
 *   BRIDGE_DOUBLE_ENDPOINT_ID     endpoint_id in chat/hello
 *                                 (default "bench")
 *   BRIDGE_DOUBLE_DRIVER          "1" configured, "0" empty seat
 *                                 (default "1")
 *   BRIDGE_DOUBLE_DRIVER_MODE     oneshot|session (default oneshot)
 *   BRIDGE_DOUBLE_DRIVER_CLASS    plain|btp|mcp (default plain)
 *   BRIDGE_DOUBLE_TOOLS_LEG       up|down|auth (default up)
 *   BRIDGE_DOUBLE_REPLY           reply text (default the labeled
 *                                 test reply below)
 *   BRIDGE_DOUBLE_CHUNK           chunk size in bytes for the
 *                                 reply stream; 3 deliberately
 *                                 splits lines and multi-byte
 *                                 UTF-8 sequences (default 3)
 *   BRIDGE_DOUBLE_TOOL            "1": emit one scripted
 *                                 tool_call/tool_result pair
 *                                 (machine_status) before the
 *                                 reply (default "0")
 *   BRIDGE_DOUBLE_SLOW_MS         when >0, the turn streams one
 *                                 partial chunk ("partial "), then
 *                                 waits this long, so a chat/stop
 *                                 can land mid-turn (default 0)
 * Behavior: connect, send chat/auth as the first line, read the
 * auth result and chat/peer, send chat/hello, then serve turns
 * until EOF: chat/turn -> chat/turn_ack (driver:"empty" and an
 * immediate error chat/done when the seat is empty), the scripted
 * tool pair when enabled, the reply in small chunks, and one
 * chat/done with the full text. chat/stop during the slow window
 * completes the turn stopped with the partial text. chat/ping is
 * answered chat/pong. Exit 0 on a clean EOF, 2 on auth refusal.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "../server/json.h"

static const char *env_or(const char *key, const char *def) {
    const char *v = getenv(key);
    return (v && *v) ? v : def;
}

static int send_line(int sock, const char *line) {
    size_t n = strlen(line);
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = send(sock, line + sent, n - sent, MSG_NOSIGNAL);
        if (w <= 0) return 0;
        sent += (size_t)w;
    }
    return send(sock, "\n", 1, MSG_NOSIGNAL) == 1;
}

/* Read one line with a timeout (ms; -1 waits forever). Returns a
 * heap line without the terminator, or NULL on EOF/timeout
 * (distinguished by *timed_out). */
static char *read_line_timeout(int sock, int timeout_ms,
                               int *timed_out) {
    if (timed_out) *timed_out = 0;
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock, &rfds);
        struct timeval tv;
        struct timeval *tvp = NULL;
        if (timeout_ms >= 0) {
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            tvp = &tv;
        }
        int ready = select(sock + 1, &rfds, NULL, NULL, tvp);
        if (ready == 0) {
            if (timed_out) *timed_out = 1;
            free(buf);
            return NULL;
        }
        if (ready < 0) {
            free(buf);
            return NULL;
        }
        char c;
        ssize_t r = recv(sock, &c, 1, 0);
        if (r <= 0) {
            free(buf);
            return NULL;
        }
        if (c == '\n') break;
        if (len + 2 > cap) {
            cap *= 2;
            char *next = (char *)realloc(buf, cap);
            if (!next) {
                free(buf);
                return NULL;
            }
            buf = next;
        }
        buf[len++] = c;
    }
    if (len && buf[len - 1] == '\r') len--;
    buf[len] = '\0';
    return buf;
}

static void send_chunk(int sock, const char *turn_id,
                       const char *text, size_t n) {
    char *frag = (char *)malloc(n + 1);
    if (!frag) return;
    memcpy(frag, text, n);
    frag[n] = '\0';
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/chunk\",\"turn_id\":");
    sb_put_json_string(&sb, turn_id);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, frag);
    sb_puts(&sb, "}");
    free(frag);
    if (sb.buf) send_line(sock, sb.buf);
    sb_free(&sb);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: bridge_double <host> <port>\n");
        return 64;
    }
    const char *token = env_or("BRIDGE_DOUBLE_TOKEN",
                               "loopback-chat-token");
    const char *endpoint = env_or("BRIDGE_DOUBLE_ENDPOINT_ID",
                                  "bench");
    int driver_configured =
        strcmp(env_or("BRIDGE_DOUBLE_DRIVER", "1"), "0") != 0;
    const char *driver_mode = env_or("BRIDGE_DOUBLE_DRIVER_MODE",
                                     "oneshot");
    const char *driver_class = env_or("BRIDGE_DOUBLE_DRIVER_CLASS",
                                      "plain");
    const char *tools_leg = env_or("BRIDGE_DOUBLE_TOOLS_LEG", "up");
    const char *reply = env_or(
        "BRIDGE_DOUBLE_REPLY",
        "bridge_double test reply: this is scripted test data, "
        "not a Muse reply.\nsecond line, with a snowman \xe2\x98\x83 "
        "in it");
    long chunk_size = strtol(env_or("BRIDGE_DOUBLE_CHUNK", "3"),
                             NULL, 10);
    if (chunk_size <= 0) chunk_size = 3;
    int with_tool =
        strcmp(env_or("BRIDGE_DOUBLE_TOOL", "0"), "1") == 0;
    long slow_ms = strtol(env_or("BRIDGE_DOUBLE_SLOW_MS", "0"),
                          NULL, 10);

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return 1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)atoi(argv[2]));
    if (inet_pton(AF_INET, argv[1], &addr.sin_addr) != 1) return 1;
    /* The real bridge retries while the rendezvous comes up;
     * the double does the same for up to ~10 s, so a harness
     * that starts it beside chatd does not lose the race with
     * chatd's listener start. */
    {
        int connected = 0;
        for (int attempt = 0; attempt < 50 && !connected; attempt++) {
            if (connect(sock, (struct sockaddr *)&addr,
                        sizeof addr) == 0) {
                connected = 1;
            } else {
                struct timeval tv;
                tv.tv_sec = 0;
                tv.tv_usec = 200 * 1000;
                select(0, NULL, NULL, NULL, &tv);
            }
        }
        if (!connected) return 1;
    }

    /* Leg B auth: the first line, per section 3.3. */
    {
        StrBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "{\"v\":1,\"type\":\"chat/auth\",\"id\":\"bd-1\""
                     ",\"token\":");
        sb_put_json_string(&sb, token);
        sb_puts(&sb, "}");
        if (sb.buf) send_line(sock, sb.buf);
        sb_free(&sb);
    }
    char *line = read_line_timeout(sock, 10000, NULL);
    if (!line || !strstr(line, "\"ok\":true")) {
        free(line);
        close(sock);
        return 2; /* auth refused (or silence): the harness reads
                   * this exit code as the refusal signal */
    }
    free(line);
    /* chat/peer follows a successful auth while the app is
     * attached. It is not consumed here: a fast sender's first
     * turn could arrive in the same window, and discarding
     * frames while hunting for the peer would lose it. The
     * serve loop below skips chat/peer frames as they come. */
    /* chat/hello with the configured driver/tools states. */
    {
        StrBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "{\"v\":1,\"type\":\"chat/hello\",\"endpoint_id\":");
        sb_put_json_string(&sb, endpoint);
        sb_printf(&sb, ",\"driver\":{\"configured\":%s,\"mode\":",
                  driver_configured ? "true" : "false");
        sb_put_json_string(&sb, driver_mode);
        sb_puts(&sb, ",\"class\":");
        sb_put_json_string(&sb, driver_class);
        sb_puts(&sb, "},\"tools\":{\"leg\":");
        sb_put_json_string(&sb, tools_leg);
        sb_puts(&sb, ",\"count\":9},\"sessions\":[]}");
        if (sb.buf) send_line(sock, sb.buf);
        sb_free(&sb);
    }

    /* Serve turns until chatd closes the connection. */
    int exit_code = 0;
    for (;;) {
        int timed_out = 0;
        line = read_line_timeout(sock, -1, &timed_out);
        if (!line) break;
        char perr[128];
        Json *root = json_parse(line, perr, sizeof perr);
        const char *type = root
                                ? json_get_string(root, "type", "")
                                : "";
        if (strcmp(type, "chat/peer") == 0) {
            /* Leg A attach/detach notice: journal-only in v1
             * (section 3.4); the double notes and moves on. */
        } else if (strcmp(type, "chat/ping") == 0) {
            send_line(sock, "{\"v\":1,\"type\":\"chat/pong\"}");
        } else if (strcmp(type, "chat/turn") == 0) {
            char turn_id[128], session_id[128];
            snprintf(turn_id, sizeof turn_id, "%s",
                     json_get_string(root, "turn_id", ""));
            snprintf(session_id, sizeof session_id, "%s",
                     json_get_string(root, "session_id", ""));
            /* Acknowledge before the driver is touched (3.5). */
            {
                StrBuf sb;
                sb_init(&sb);
                sb_puts(&sb, "{\"v\":1,\"type\":\"chat/turn_ack\","
                             "\"turn_id\":");
                sb_put_json_string(&sb, turn_id);
                sb_puts(&sb, ",\"session_id\":");
                sb_put_json_string(&sb, session_id);
                sb_puts(&sb, ",\"driver\":");
                sb_put_json_string(&sb, driver_configured
                                            ? "ready"
                                            : "empty");
                sb_puts(&sb, "}");
                if (sb.buf) send_line(sock, sb.buf);
                sb_free(&sb);
            }
            if (!driver_configured) {
                /* The empty seat completes at once with its
                 * error (sections 3.5, 3.7). */
                StrBuf sb;
                sb_init(&sb);
                sb_puts(&sb, "{\"v\":1,\"type\":\"chat/done\","
                             "\"turn_id\":");
                sb_put_json_string(&sb, turn_id);
                sb_puts(&sb, ",\"session_id\":");
                sb_put_json_string(&sb, session_id);
                sb_puts(&sb, ",\"state\":\"error\",\"exit_code\":-1,"
                             "\"images_delivered\":\"none\","
                             "\"text\":\"\",\"error\":");
                sb_put_json_string(
                    &sb,
                    "no agent driver is configured on the bench");
                sb_puts(&sb, "}");
                if (sb.buf) send_line(sock, sb.buf);
                sb_free(&sb);
                json_free(root);
                free(line);
                continue;
            }
            if (slow_ms > 0) {
                /* Stream a partial chunk, then wait: a chat/stop
                 * in the window ends the turn stopped. */
                send_chunk(sock, turn_id, "partial ", 8);
                int stopped = 0;
                int waited = 0;
                while (waited < slow_ms) {
                    int to = 0;
                    char *inner = read_line_timeout(sock, 100,
                                                    &to);
                    if (!inner) {
                        if (!to) { stopped = -1; break; }
                        waited += 100;
                        continue;
                    }
                    if (strstr(inner, "\"chat/stop\"")) stopped = 1;
                    free(inner);
                    if (stopped) break;
                    waited += 100;
                }
                StrBuf sb;
                sb_init(&sb);
                sb_puts(&sb, "{\"v\":1,\"type\":\"chat/done\","
                             "\"turn_id\":");
                sb_put_json_string(&sb, turn_id);
                sb_puts(&sb, ",\"session_id\":");
                sb_put_json_string(&sb, session_id);
                if (stopped == 1) {
                    sb_puts(&sb, ",\"state\":\"stopped\","
                                 "\"exit_code\":0,"
                                 "\"images_delivered\":\"none\","
                                 "\"text\":\"partial \"}");
                } else {
                    sb_puts(&sb, ",\"state\":\"ok\","
                                 "\"exit_code\":0,"
                                 "\"images_delivered\":\"none\","
                                 "\"text\":");
                    sb_put_json_string(&sb, "partial reply done");
                    sb_puts(&sb, "}");
                }
                if (sb.buf) send_line(sock, sb.buf);
                sb_free(&sb);
                json_free(root);
                free(line);
                if (stopped < 0) break;
                continue;
            }
            if (with_tool) {
                StrBuf sb;
                sb_init(&sb);
                sb_puts(&sb, "{\"v\":1,\"type\":\"chat/tool_call\","
                             "\"turn_id\":");
                sb_put_json_string(&sb, turn_id);
                sb_puts(&sb, ",\"call_id\":\"t3\",\"tool\":"
                             "\"machine_status\",\"summary\":"
                             "\"machine_status\"}");
                if (sb.buf) send_line(sock, sb.buf);
                sb_free(&sb);
                sb_init(&sb);
                sb_puts(&sb, "{\"v\":1,\"type\":\"chat/tool_result\","
                             "\"turn_id\":");
                sb_put_json_string(&sb, turn_id);
                sb_puts(&sb, ",\"call_id\":\"t3\",\"tool\":"
                             "\"machine_status\",\"is_error\":false,"
                             "\"summary\":\"machine_status ok\","
                             "\"text\":\"bench test machine\\nall "
                             "nominal\"}");
                if (sb.buf) send_line(sock, sb.buf);
                sb_free(&sb);
            }
            /* The reply, streamed in small chunks: the chunk size
             * deliberately splits lines and UTF-8 sequences. */
            size_t rlen = strlen(reply);
            for (size_t off = 0; off < rlen;) {
                size_t n = (size_t)chunk_size;
                if (off + n > rlen) n = rlen - off;
                send_chunk(sock, turn_id, reply + off, n);
                off += n;
            }
            /* One chat/done with the full record (3.7). */
            {
                StrBuf sb;
                sb_init(&sb);
                sb_puts(&sb, "{\"v\":1,\"type\":\"chat/done\","
                             "\"turn_id\":");
                sb_put_json_string(&sb, turn_id);
                sb_puts(&sb, ",\"session_id\":");
                sb_put_json_string(&sb, session_id);
                sb_puts(&sb, ",\"state\":\"ok\",\"exit_code\":0,"
                             "\"images_delivered\":\"stdin\","
                             "\"text\":");
                sb_put_json_string(&sb, reply);
                sb_puts(&sb, "}");
                if (sb.buf) send_line(sock, sb.buf);
                sb_free(&sb);
            }
        }
        json_free(root);
        free(line);
    }
    close(sock);
    return exit_code;
}
