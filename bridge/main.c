#define _POSIX_C_SOURCE 200809L
/* main.c - tether-bridge lifecycle (docs/CHAT-SPAN.md section 5).
 *
 * One process, one turn at a time. Two independently supervised
 * outbound legs (B chat, C tools), each dialed through the
 * runtime proxy and retried with backoff 2/5/15/30/60 s jittered,
 * forever, until shutdown. SIGTERM/Ctrl-C finishes the current
 * journal write, closes both legs, and exits.
 *
 * Failure honesty (section 5.7): Leg C down = chat continues
 * tool-less, stated in hello, status, and journal; a tool call is
 * never answered with a fabricated or cached result. Leg B down
 * = no turns are accepted from anywhere and no replies are
 * queued; a turn in flight at the loss is journaled
 * aborted-by-peer with its partial text preserved and its
 * chat/done is never sent. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../server/json.h"
#include "chat_client.h"
#include "config.h"
#include "driver.h"
#include "journal.h"
#include "mcp_client.h"
#include "proxy.h"
#include "toolproto.h"

static BridgeConfig g_cfg;
static ChatLeg g_chat;
static McpLeg g_mcp;
static volatile sig_atomic_t g_stop = 0;

static int g_chat_backoff_idx = 0;
static int g_mcp_backoff_idx = 0;
static long g_chat_next_try_ms = 0;
static long g_mcp_next_try_ms = 0;
static int g_chat_first_attempt = 1;
static int g_mcp_first_attempt = 1;
static long g_last_probe_ms = 0;
static int g_app_present = 0;

/* Leg E rendezvous (class mcp): Unix domain socket only. */
static int g_rv_fd = -1;
static char g_rv_path[BRIDGE_PATH_MAX];

static const int BACKOFF_S[] = { 2, 5, 15, 30, 60 };

static void on_signal(int sig) { (void)sig; g_stop = 1; }

static long backoff_ms(int *idx) {
    int i = *idx;
    if (i >= 5) i = 4;
    else (*idx)++;
    long base = BACKOFF_S[i] * 1000L;
    long jitter = (long)(rand() % (int)(base / 5 + 1)); /* up to +20% */
    return base + jitter;
}

static const char *proxy_mode_name(void) {
    switch (g_cfg.proxy_mode) {
    case PROXY_OFF: return "off";
    case PROXY_EXPLICIT: return "explicit";
    default: return "env3130";
    }
}

static const char *tools_leg_word(void) {
    if (!g_cfg.leg_c_enabled) return "down";
    if (g_mcp.up) return "up";
    if (g_mcp.auth_refused) return "auth";
    return "down";
}

/* ---- frame sending helpers ------------------------------------ */

static int send_frame(const char *json) { return chat_leg_send(&g_chat, json); }

static void send_error_frame(const char *code, const char *text) {
    StrBuf sb; sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/error\",\"code\":");
    sb_put_json_string(&sb, code);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text);
    sb_putc(&sb, '}');
    if (sb.buf) send_frame(sb.buf);
    sb_free(&sb);
}

static void send_hello(void) {
    char ids[32][128];
    int n = conv_journal_list_sessions(&g_cfg, ids, 32);
    StrBuf sb; sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/hello\",\"endpoint_id\":");
    sb_put_json_string(&sb, g_cfg.endpoint_id);
    sb_printf(&sb, ",\"driver\":{\"configured\":%s,\"mode\":", driver_is_configured(&g_cfg) ? "true" : "false");
    sb_put_json_string(&sb, g_cfg.driver_mode);
    sb_puts(&sb, ",\"class\":");
    sb_put_json_string(&sb, g_cfg.driver_class);
    sb_puts(&sb, "},\"tools\":{\"leg\":");
    sb_put_json_string(&sb, tools_leg_word());
    sb_printf(&sb, ",\"count\":%d},\"sessions\":[", g_mcp.up ? g_mcp.tool_count : 0);
    for (int i = 0; i < n; i++) {
        if (i) sb_putc(&sb, ',');
        sb_put_json_string(&sb, ids[i]);
    }
    sb_puts(&sb, "]}");
    if (sb.buf) send_frame(sb.buf);
    sb_free(&sb);
    bridge_journalf("chat hello sent driver_configured=%d tools_leg=%s tools_count=%d sessions=%d",
                    driver_is_configured(&g_cfg), tools_leg_word(),
                    g_mcp.up ? g_mcp.tool_count : 0, n);
}

/* ---- tool relay (shared by the btp hook and the shim) --------- */

/* Relay one driver tool call. Fills *out_text (malloc'd) and
 * *out_is_error. Emits chat/tool_call before relaying and
 * chat/tool_result after, when emit_frames is set and a turn is
 * active (turn_id non-NULL). Never fabricates a result. */
static void relay_tool_call(const char *turn_id, const char *call_id,
                            const char *tool, const char *args_json,
                            char **out_text, int *out_is_error) {
    *out_text = NULL;
    *out_is_error = 1;
    char errj[64];
    Json *args = args_json ? json_parse(args_json, errj, sizeof errj) : NULL;
    char summary[512];
    tp_tool_summary(summary, sizeof summary, tool, args);
    long started = tp_now_ms();

    if (!tp_tool_known(g_mcp.tool_names, g_mcp.tool_count, tool) && g_mcp.tool_count > 0) {
        /* Unknown name: local error, never relayed (section 5.6). */
        char msg[256];
        snprintf(msg, sizeof msg, "unknown tool '%s': it is not in the Tether tool list", tool ? tool : "");
        bridge_journalf("tool call refused locally tool=%s reason=unknown-tool", tool ? tool : "");
        if (turn_id) {
            StrBuf sb; sb_init(&sb);
            sb_puts(&sb, "{\"v\":1,\"type\":\"chat/tool_call\",\"turn_id\":");
            sb_put_json_string(&sb, turn_id);
            sb_puts(&sb, ",\"call_id\":");
            sb_put_json_string(&sb, call_id);
            sb_puts(&sb, ",\"tool\":");
            sb_put_json_string(&sb, tool);
            sb_puts(&sb, ",\"summary\":");
            sb_put_json_string(&sb, summary);
            sb_putc(&sb, '}');
            if (sb.buf) send_frame(sb.buf);
            sb_free(&sb);
            StrBuf rb; sb_init(&rb);
            sb_puts(&rb, "{\"v\":1,\"type\":\"chat/tool_result\",\"turn_id\":");
            sb_put_json_string(&rb, turn_id);
            sb_puts(&rb, ",\"call_id\":");
            sb_put_json_string(&rb, call_id);
            sb_puts(&rb, ",\"tool\":");
            sb_put_json_string(&rb, tool);
            sb_puts(&rb, ",\"is_error\":true,\"summary\":");
            sb_put_json_string(&rb, msg);
            sb_puts(&rb, ",\"text\":");
            sb_put_json_string(&rb, msg);
            sb_putc(&rb, '}');
            if (rb.buf) send_frame(rb.buf);
            sb_free(&rb);
        }
        *out_text = tp_strdup(msg);
        if (args) json_free(args);
        return;
    }

    if (turn_id) {
        StrBuf sb; sb_init(&sb);
        sb_puts(&sb, "{\"v\":1,\"type\":\"chat/tool_call\",\"turn_id\":");
        sb_put_json_string(&sb, turn_id);
        sb_puts(&sb, ",\"call_id\":");
        sb_put_json_string(&sb, call_id);
        sb_puts(&sb, ",\"tool\":");
        sb_put_json_string(&sb, tool);
        sb_puts(&sb, ",\"summary\":");
        sb_put_json_string(&sb, summary);
        sb_putc(&sb, '}');
        if (sb.buf) send_frame(sb.buf);
        sb_free(&sb);
    }

    const char *result_text;
    int is_error;
    char *owned_text = NULL;
    McpCallResult mr;
    memset(&mr, 0, sizeof mr);
    int have_mr = 0;
    if (!g_mcp.up) {
        result_text = "the Tether tool connection is down";
        is_error = 1;
        bridge_journalf("tool call refused locally tool=%s reason=leg-c-down summary=%s", tool, summary);
    } else {
        mr = mcp_call(&g_mcp, tool, args_json);
        have_mr = 1;
        if (mr.leg_down) {
            result_text = "the Tether tool connection is down";
            is_error = 1;
            bridge_journalf("leg C down during tool call tool=%s; the call was answered locally as down, not relayed", tool);
        } else {
            owned_text = mr.text;
            result_text = owned_text ? owned_text : "";
            is_error = mr.is_error;
            bridge_journalf("tool call tool=%s summary=%s is_error=%d duration_ms=%ld",
                            tool, summary, is_error, tp_now_ms() - started);
        }
    }

    if (turn_id) {
        /* Wire cap: 64 KiB of result text toward the app; the full
         * text still reaches the driver locally (section 3.7). */
        StrBuf rb; sb_init(&rb);
        sb_puts(&rb, "{\"v\":1,\"type\":\"chat/tool_result\",\"turn_id\":");
        sb_put_json_string(&rb, turn_id);
        sb_puts(&rb, ",\"call_id\":");
        sb_put_json_string(&rb, call_id);
        sb_puts(&rb, ",\"tool\":");
        sb_put_json_string(&rb, tool);
        sb_printf(&rb, ",\"is_error\":%s,\"summary\":", is_error ? "true" : "false");
        char one[256];
        bridge_oneline(one, sizeof one, result_text, 200);
        sb_put_json_string(&rb, one);
        sb_puts(&rb, ",\"text\":");
        size_t tl = strlen(result_text);
        int truncated = tl > 64 * 1024;
        if (truncated) {
            char *cut = strndup(result_text, 64 * 1024);
            sb_put_json_string(&rb, cut);
            free(cut);
            sb_puts(&rb, ",\"truncated\":true");
        } else sb_put_json_string(&rb, result_text);
        if (have_mr && mr.image_data) {
            sb_puts(&rb, ",\"image\":{\"name\":");
            sb_put_json_string(&rb, mr.image_name ? mr.image_name : "capture_screen.png");
            sb_puts(&rb, ",\"mime\":");
            sb_put_json_string(&rb, mr.image_mime ? mr.image_mime : "image/png");
            sb_puts(&rb, ",\"data\":");
            sb_put_json_string(&rb, mr.image_data);
            sb_putc(&rb, '}');
        }
        sb_putc(&rb, '}');
        if (rb.buf) send_frame(rb.buf);
        sb_free(&rb);
    }

    *out_text = tp_strdup(result_text);
    *out_is_error = is_error;
    if (have_mr) mcp_call_result_free(&mr);
    if (args) json_free(args);
}

/* ---- Leg E rendezvous service ---------------------------------- */

static void rendezvous_start(void) {
    snprintf(g_rv_path, sizeof g_rv_path, "%.*s/bridge-tools.sock", 900, g_cfg.data_dir);
    unlink(g_rv_path);
    g_rv_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (g_rv_fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%.*s", 100, g_rv_path);
    if (bind(g_rv_fd, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(g_rv_fd, 4) < 0) {
        close(g_rv_fd);
        g_rv_fd = -1;
        return;
    }
    int flags = fcntl(g_rv_fd, F_GETFL, 0);
    fcntl(g_rv_fd, F_SETFL, flags | O_NONBLOCK);
    bridge_journalf("leg E rendezvous listening on unix socket %s (bench-local, same-uid)", g_rv_path);
}

static void rendezvous_stop(void) {
    if (g_rv_fd >= 0) close(g_rv_fd);
    g_rv_fd = -1;
    if (g_rv_path[0]) unlink(g_rv_path);
}

/* Service one pending rendezvous connection, if any (blocking per
 * connection for at most a short read; shim connections are
 * one-request-per-connect in this implementation's shim). */
static void rendezvous_service(void) {
    if (g_rv_fd < 0) return;
    int c = accept(g_rv_fd, NULL, NULL);
    if (c < 0) return;
    LineReader lr;
    lr_init(&lr, c);
    int why = 0;
    char *line = lr_read_line(&lr, 2000, &why);
    if (line) {
        char err[64];
        Json *j = json_parse(line, err, sizeof err);
        StrBuf rb; sb_init(&rb);
        if (j) {
            const char *type = json_get_string(j, "type", "");
            if (strcmp(type, "tools_list") == 0) {
                sb_puts(&rb, "{\"tools\":");
                sb_puts(&rb, g_mcp.tools_json ? g_mcp.tools_json : "[]");
                sb_puts(&rb, ",\"tools_json\":");
                sb_put_json_string(&rb, g_mcp.tools_json ? g_mcp.tools_json : "[]");
                sb_putc(&rb, '}');
            } else if (strcmp(type, "tools_call") == 0) {
                const char *name = json_get_string(j, "name", "");
                const Json *a = json_get(j, "arguments");
                char *aj = tp_json_serialize(a);
                char *text = NULL;
                int is_error = 1;
                relay_tool_call(NULL, "shim", name, aj, &text, &is_error);
                sb_puts(&rb, "{\"is_error\":");
                sb_puts(&rb, is_error ? "true" : "false");
                sb_puts(&rb, ",\"text\":");
                sb_put_json_string(&rb, text ? text : "");
                sb_putc(&rb, '}');
                free(aj);
                free(text);
            } else {
                sb_puts(&rb, "{\"is_error\":true,\"text\":\"unknown rendezvous request\"}");
            }
            json_free(j);
        } else {
            sb_puts(&rb, "{\"is_error\":true,\"text\":\"bad rendezvous frame\"}");
        }
        if (rb.buf) net_send_all(c, rb.buf, rb.len);
        net_send_all(c, "\n", 1);
        sb_free(&rb);
        free(line);
    }
    close(c);
}

/* ---- turn handling ---------------------------------------------- */

typedef struct {
    char turn_id[128];
    char session_id[128];
    int stop_requested;
    int peer_gone;
} TurnCtx;

static void hook_chunk(void *ctx, const char *text) {
    TurnCtx *tc = (TurnCtx *)ctx;
    if (tc->peer_gone || !g_chat.up) return;
    StrBuf sb; sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/chunk\",\"turn_id\":");
    sb_put_json_string(&sb, tc->turn_id);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text);
    sb_putc(&sb, '}');
    if (sb.buf) send_frame(sb.buf);
    sb_free(&sb);
}

static void hook_activity(void *ctx, const char *kind, const char *text) {
    TurnCtx *tc = (TurnCtx *)ctx;
    if (tc->peer_gone || !g_chat.up) return;
    StrBuf sb; sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/activity\",\"turn_id\":");
    sb_put_json_string(&sb, tc->turn_id);
    sb_puts(&sb, ",\"kind\":");
    sb_put_json_string(&sb, kind);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text);
    sb_putc(&sb, '}');
    if (sb.buf) send_frame(sb.buf);
    sb_free(&sb);
}

static void hook_tool_call(void *ctx, const char *call_id, const char *tool,
                           const char *args_json, char **result_text, int *result_is_error) {
    TurnCtx *tc = (TurnCtx *)ctx;
    relay_tool_call(tc->turn_id, call_id, tool, args_json, result_text, result_is_error);
    /* The conversation journal gains a tool turn (summary +
     * wire-capped text), per section 5.5. */
    char summary[512];
    char err[64];
    Json *args = json_parse(args_json, err, sizeof err);
    tp_tool_summary(summary, sizeof summary, tool, args);
    if (args) json_free(args);
    StrBuf tb; sb_init(&tb);
    sb_printf(&tb, "%s -> %s: ", summary, *result_is_error ? "error" : "ok");
    const char *t = *result_text ? *result_text : "";
    size_t tl = strlen(t);
    if (tl > 64 * 1024) {
        char *cut = strndup(t, 64 * 1024);
        sb_puts(&tb, cut);
        free(cut);
    } else sb_puts(&tb, t);
    conv_journal_append(&g_cfg, tc->session_id, "tool", *result_is_error ? "error" : "ok",
                        tb.buf ? tb.buf : "");
    sb_free(&tb);
}

static int hook_periodic(void *ctx) {
    TurnCtx *tc = (TurnCtx *)ctx;
    rendezvous_service();
    if (g_stop) return 1;
    if (!g_chat.up) { tc->peer_gone = 1; return 2; }
    /* Watch Leg B for a chat/stop or a drop while the turn runs. */
    if (lr_ready(&g_chat.lr)) {
        int why = 0;
        char *line = lr_read_line(&g_chat.lr, 0, &why);
        if (!line) {
            if (why == 0) { /* EOF */
                chat_leg_close(&g_chat);
                tc->peer_gone = 1;
                bridge_journalf("leg B lost mid-turn turn=%s; the turn will be journaled aborted-by-peer", tc->turn_id);
                return 2;
            }
            return 0;
        }
        char err[64];
        Json *j = json_parse(line, err, sizeof err);
        free(line);
        if (j) {
            const char *type = json_get_string(j, "type", "");
            if (strcmp(type, "chat/stop") == 0) {
                const char *tid = json_get_string(j, "turn_id", "");
                if (strcmp(tid, tc->turn_id) == 0) {
                    tc->stop_requested = 1;
                    json_free(j);
                    return 1;
                }
                send_error_frame("no_such_turn", "chat/stop named a turn that is not in flight");
            } else if (strcmp(type, "chat/ping") == 0) {
                send_frame("{\"v\":1,\"type\":\"chat/pong\"}");
            }
            /* Other frames during a turn are not expected; the
             * turn serialization rule answers new turns busy from
             * the main loop, and mid-turn arrivals are journaled. */
            else if (strcmp(type, "chat/turn") == 0) {
                send_error_frame("busy", "a turn is already in flight");
            }
            json_free(j);
        }
    }
    return 0;
}

static const char *ext_for_image(const char *name, const char *mime) {
    if (name) {
        const char *dot = strrchr(name, '.');
        if (dot && strlen(dot) <= 5) return dot + 1;
    }
    if (mime && strstr(mime, "jpeg")) return "jpg";
    if (mime && strstr(mime, "gif")) return "gif";
    if (mime && strstr(mime, "bmp")) return "bmp";
    return "png";
}

static void handle_turn(const Json *frame) {
    const char *turn_id = json_get_string(frame, "turn_id", "");
    const char *session_id = json_get_string(frame, "session_id", "");
    const char *text = json_get_string(frame, "text", "");
    if (!turn_id[0] || !session_id[0]) {
        send_error_frame("bad_frame", "chat/turn requires turn_id and session_id");
        return;
    }
    long started = tp_now_ms();
    int configured = driver_is_configured(&g_cfg);
    int is_new = !conv_journal_exists(&g_cfg, session_id);

    /* Image carriage: write the inbox files (section 3.6). */
    const Json *images = json_get(frame, "images");
    int image_count = 0;
    char **image_paths = NULL;
    char *images_json = NULL;
    if (images && images->type == JSON_ARRAY && images->count > 0) {
        images_json = tp_json_serialize(images);
        image_count = (int)images->count;
        image_paths = (char **)calloc((size_t)image_count, sizeof(char *));
        for (int i = 0; i < image_count; i++) {
            const Json *im = images->items[i];
            const char *name = json_get_string(im, "name", "image.png");
            const char *mime = json_get_string(im, "mime", "image/png");
            const char *data = json_get_string(im, "data", "");
            size_t out_len = 0;
            unsigned char *bytes = tp_b64_decode(data, &out_len);
            char path[BRIDGE_PATH_MAX];
            snprintf(path, sizeof path, "%.*s/%.*s.img%d.%s", 700, g_cfg.chat_journal_dir,
                     128, session_id, i, ext_for_image(name, mime));
            image_paths[i] = tp_strdup(path);
            if (bytes) {
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(bytes, 1, out_len, f); fclose(f); }
                bridge_journalf("image inbox turn=%s file=%s bytes=%zu", turn_id, path, out_len);
                free(bytes);
            }
        }
    }

    /* turn_ack before the driver is touched (section 3.5). */
    {
        StrBuf sb; sb_init(&sb);
        sb_puts(&sb, "{\"v\":1,\"type\":\"chat/turn_ack\",\"turn_id\":");
        sb_put_json_string(&sb, turn_id);
        sb_puts(&sb, ",\"session_id\":");
        sb_put_json_string(&sb, session_id);
        sb_puts(&sb, ",\"driver\":");
        sb_put_json_string(&sb, !configured ? "empty" :
                         (driver_session_alive(session_id) ? "ready" : "starting"));
        sb_putc(&sb, '}');
        if (sb.buf) send_frame(sb.buf);
        sb_free(&sb);
    }

    conv_journal_append(&g_cfg, session_id, "user", NULL, text);
    bridge_journalf("turn start session=%s turn=%s driver=%s/%s images=%d",
                    session_id, turn_id, g_cfg.driver_mode, g_cfg.driver_class, image_count);

    /* Assemble the driver's context. */
    int truncated = 0;
    char *transcript = conv_journal_transcript(&g_cfg, session_id, &truncated);
    /* The transcript now includes the just-appended user turn;
     * the assembled text wants prior turns only as history plus
     * the new message once. Simplest faithful shape: seed (when
     * relevant) + transcript of prior turns is approximated by
     * using the transcript minus the last user line is fragile;
     * instead the history is the transcript as rendered BEFORE
     * this append would have been ideal. We therefore rebuild:
     * history = transcript with the final "user: <text>" line
     * removed when present. */
    StrBuf assembled; sb_init(&assembled);
    {
        char *seed = tp_build_seed_block(&g_cfg, session_id, g_mcp.up);
        sb_puts(&assembled, seed);
        free(seed);
        /* history: transcript lines except the trailing user turn */
        char *hist = transcript ? tp_strdup(transcript) : tp_strdup("");
        char suffix[64];
        snprintf(suffix, sizeof suffix, "user: ");
        size_t hl = strlen(hist);
        /* find last occurrence of "\nuser: " or leading "user: " */
        char *last = NULL;
        for (char *p = hist; *p; p++) if (strncmp(p, "user: ", 6) == 0) last = p;
        (void)suffix;
        if (last) *last = '\0';
        hl = strlen(hist);
        (void)hl;
        if (truncated) sb_puts(&assembled, "[transcript truncated to the last 128 KiB]\n");
        sb_puts(&assembled, hist);
        free(hist);
        sb_puts(&assembled, text);
        sb_putc(&assembled, '\n');
        if (image_count > 0 && strcmp(g_cfg.driver_class, "plain") == 0 &&
            !strstr(g_cfg.driver_args, "{images}")) {
            sb_puts(&assembled, "[attached images]\n");
            for (int i = 0; i < image_count; i++) {
                sb_puts(&assembled, image_paths[i]);
                sb_putc(&assembled, '\n');
            }
        }
    }
    free(transcript);

    TurnCtx tc;
    memset(&tc, 0, sizeof tc);
    snprintf(tc.turn_id, sizeof tc.turn_id, "%s", turn_id);
    snprintf(tc.session_id, sizeof tc.session_id, "%s", session_id);
    DriverHooks hooks;
    hooks.ctx = &tc;
    hooks.on_chunk = hook_chunk;
    hooks.on_activity = hook_activity;
    hooks.on_tool_call = hook_tool_call;
    hooks.periodic = hook_periodic;
    DriverTurn dt;
    memset(&dt, 0, sizeof dt);
    dt.session_id = session_id;
    dt.turn_id = turn_id;
    dt.message = text;
    dt.assembled = assembled.buf ? assembled.buf : "";
    dt.images_json = images_json;
    dt.image_paths = image_paths;
    dt.image_count = image_count;
    dt.is_new_session = is_new;

    DriverResult dr = driver_run_turn(&g_cfg, &dt, &hooks);
    sb_free(&assembled);

    const char *state =
        dr.state == DRV_OK ? "ok" :
        dr.state == DRV_STOPPED ? "stopped" :
        dr.state == DRV_DRIVER_GONE ? "driver_gone" : "error";

    if (dr.state == DRV_PEER_GONE || tc.peer_gone) {
        /* Aborted by peer: partial text preserved in both
         * journals, done never sent (section 5.7). */
        conv_journal_append(&g_cfg, session_id, "assistant", "aborted-by-peer",
                            dr.text ? dr.text : "");
        bridge_journalf("turn aborted-by-peer session=%s turn=%s partial_bytes=%zu duration_ms=%ld",
                        session_id, turn_id, dr.text ? strlen(dr.text) : 0, tp_now_ms() - started);
    } else {
        conv_journal_append(&g_cfg, session_id, "assistant",
                            dr.state == DRV_OK ? "ok" : state, dr.text ? dr.text : "");
        bridge_journalf("turn end session=%s turn=%s state=%s exit_code=%d reply_bytes=%zu duration_ms=%ld tools_leg=%s",
                        session_id, turn_id, state, dr.exit_code,
                        dr.text ? strlen(dr.text) : 0, tp_now_ms() - started, tools_leg_word());
        StrBuf sb; sb_init(&sb);
        sb_puts(&sb, "{\"v\":1,\"type\":\"chat/done\",\"turn_id\":");
        sb_put_json_string(&sb, turn_id);
        sb_puts(&sb, ",\"session_id\":");
        sb_put_json_string(&sb, session_id);
        sb_puts(&sb, ",\"state\":");
        sb_put_json_string(&sb, state);
        sb_printf(&sb, ",\"exit_code\":%d,\"images_delivered\":", dr.exit_code);
        sb_put_json_string(&sb, dr.images_delivered);
        if (!g_mcp.up) sb_puts(&sb, ",\"tools_leg\":\"down\"");
        sb_puts(&sb, ",\"text\":");
        const char *full = dr.text ? dr.text : "";
        size_t fl = strlen(full);
        if (fl > 4 * 1024 * 1024) {
            char *cut = strndup(full, 4 * 1024 * 1024);
            sb_put_json_string(&sb, cut);
            free(cut);
            sb_puts(&sb, ",\"truncated\":true");
        } else sb_put_json_string(&sb, full);
        if (dr.state != DRV_OK) {
            sb_puts(&sb, ",\"error\":");
            sb_put_json_string(&sb, dr.error[0] ? dr.error : "the turn did not complete");
        }
        sb_putc(&sb, '}');
        if (sb.buf) send_frame(sb.buf);
        sb_free(&sb);
    }
    free(dr.text);
    for (int i = 0; i < image_count; i++) free(image_paths[i]);
    free(image_paths);
    free(images_json);
}

/* ---- leg supervisors -------------------------------------------- */

static void chat_supervise(void) {
    if (!g_cfg.leg_b_enabled || g_chat.up) return;
    long now = tp_now_ms();
    if (now < g_chat_next_try_ms) return;
    char err[256];
    bridge_journalf("leg B connect attempt chat_host=%s chat_port=%d", g_cfg.chat_host, g_cfg.chat_port);
    if (chat_leg_connect(&g_chat, &g_cfg, g_chat_first_attempt, err, sizeof err)) {
        g_chat_first_attempt = 0;
        g_chat_backoff_idx = 0;
        bridge_journalf("leg B auth ok");
        send_hello();
    } else {
        bridge_journalf("leg B %s: %s", g_chat.auth_refused ? "auth refused" : "down", err);
        long wait = backoff_ms(&g_chat_backoff_idx);
        g_chat_next_try_ms = tp_now_ms() + wait;
        bridge_journalf("leg B retry in %ld ms", wait);
    }
}

static void mcp_supervise(void) {
    if (!g_cfg.leg_c_enabled || g_mcp.up) return;
    long now = tp_now_ms();
    if (now < g_mcp_next_try_ms) return;
    char err[256];
    bridge_journalf("leg C connect attempt server_host=%s server_port=%d", g_cfg.server_host, g_cfg.server_port);
    if (mcp_leg_connect(&g_mcp, &g_cfg, g_mcp_first_attempt, err, sizeof err)) {
        g_mcp_first_attempt = 0;
        g_mcp_backoff_idx = 0;
        g_last_probe_ms = tp_now_ms();
        {
            char names[1024];
            size_t off = 0;
            names[0] = '\0';
            for (int i = 0; i < g_mcp.tool_count; i++)
                off += (size_t)snprintf(names + off, sizeof names - off, "%s%s",
                                        i ? "," : "", g_mcp.tool_names[i]);
            bridge_journalf("leg C auth ok; tools/list cached count=%d tools=%s", g_mcp.tool_count, names);
        }
        if (g_chat.up) send_hello(); /* tools state changed: hello refreshes it */
    } else {
        bridge_journalf("leg C %s: %s", g_mcp.auth_refused ? "auth refused" : "down", err);
        long wait = backoff_ms(&g_mcp_backoff_idx);
        g_mcp_next_try_ms = tp_now_ms() + wait;
        bridge_journalf("leg C retry in %ld ms", wait);
    }
}

static void chat_pump_once(void) {
    if (!g_chat.up) return;
    long now = tp_now_ms();
    /* Heartbeat: a ping every 20 s of inactivity; three missed
     * pongs (no frame at all for 60 s after pings) declare the
     * leg down (section 2.2). Any received frame resets the
     * miss count, chatd's pong included. */
    if (now - g_chat.last_rx_ms >= 20000 && now - g_chat.last_ping_ms >= 20000) {
        if (g_chat.missed_pongs >= 3) {
            bridge_journalf("leg B heartbeat loss: three missed pongs; declaring the leg down and redialing");
            chat_leg_close(&g_chat);
            g_chat_backoff_idx = 0;
            g_chat_next_try_ms = 0;
            return;
        }
        send_frame("{\"v\":1,\"type\":\"chat/ping\"}");
        g_chat.last_ping_ms = now;
        g_chat.missed_pongs++;
    }
    if (!lr_ready(&g_chat.lr)) return;
    int why = 0;
    char *line = lr_read_line(&g_chat.lr, 0, &why);
    if (!line) {
        if (why == 0) {
            bridge_journalf("leg B closed by the rendezvous; redialing");
            chat_leg_close(&g_chat);
            g_chat_backoff_idx = 0;
            g_chat_next_try_ms = 0;
        }
        return;
    }
    g_chat.last_rx_ms = tp_now_ms();
    g_chat.missed_pongs = 0;
    if (strlen(line) > 1024 * 1024) {
        bridge_journalf("protocol error: oversized frame on leg B dropped (length %zu)", strlen(line));
        send_error_frame("line_too_long", "a frame exceeded the 1 MiB line cap and was dropped");
        free(line);
        return;
    }
    char err[64];
    Json *j = json_parse(line, err, sizeof err);
    if (!j) {
        bridge_journalf("protocol error: a leg B frame was not valid JSON (length %zu)", strlen(line));
        send_error_frame("bad_frame", "a frame was not valid JSON");
        free(line);
        return;
    }
    const char *type = json_get_string(j, "type", "");
    if (strcmp(type, "chat/turn") == 0) {
        handle_turn(j);
    } else if (strcmp(type, "chat/ping") == 0) {
        send_frame("{\"v\":1,\"type\":\"chat/pong\"}");
    } else if (strcmp(type, "chat/pong") == 0) {
        /* heartbeat answer; last_rx already updated */
    } else if (strcmp(type, "chat/peer") == 0) {
        const char *app = json_get_string(j, "app", "");
        g_app_present = strcmp(app, "present") == 0;
        bridge_journalf("chat peer app=%s", app);
    } else if (strcmp(type, "chat/stop") == 0) {
        send_error_frame("no_such_turn", "chat/stop named a turn that is not in flight");
    } else if (strcmp(type, "chat/hello") == 0) {
        send_hello();
    } else {
        bridge_journalf("protocol error: unknown leg B frame type '%s'", type);
        send_error_frame("unknown_type", "that frame type is not part of chat/1");
    }
    json_free(j);
    free(line);
}

int main(int argc, char **argv) {
    srand((unsigned)(time(NULL) ^ getpid()));
    const char *conf_path = argc > 1 ? argv[1] : NULL;
    if (!bridge_config_load(&g_cfg, conf_path)) {
        fprintf(stderr, "tether-bridge: %s\n", g_cfg.parse_error);
        /* Journal the refusal when a journal path is known. */
        journal_set_config(&g_cfg);
        bridge_journalf("bridge start refused: %s", g_cfg.parse_error);
        return 1;
    }
    journal_set_config(&g_cfg);
    chat_leg_init(&g_chat);
    mcp_leg_init(&g_mcp);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    bridge_journalf("bridge start endpoint_id=%s server=%s:%d chat=%s:%d proxy=%s driver_command=%s driver_mode=%s driver_class=%s",
                    g_cfg.endpoint_id,
                    g_cfg.server_host[0] ? g_cfg.server_host : "(unset)", g_cfg.server_port,
                    g_cfg.chat_host[0] ? g_cfg.chat_host : "(unset)", g_cfg.chat_port,
                    proxy_mode_name(),
                    g_cfg.driver_command[0] ? g_cfg.driver_command : "(empty seat)",
                    g_cfg.driver_mode, g_cfg.driver_class);
    if (g_cfg.proxy_mode == PROXY_OFF)
        bridge_journalf("proxy=off in use: direct connections (bench-local tests only)");
    if (!g_cfg.leg_b_enabled)
        bridge_journalf("leg B disabled: %s", g_cfg.leg_b_disabled_reason);
    if (!g_cfg.leg_c_enabled)
        bridge_journalf("leg C disabled: %s", g_cfg.leg_c_disabled_reason);
    if (!driver_is_configured(&g_cfg))
        bridge_journalf("driver seat empty: no driver_command configured; turns will complete with the empty-seat error");

    rendezvous_start();

    while (!g_stop) {
        chat_supervise();
        mcp_supervise();
        chat_pump_once();
        rendezvous_service();
        driver_reap_idle(&g_cfg);
        /* Leg C probe every 60 s while believed up. */
        if (g_mcp.up && tp_now_ms() - g_last_probe_ms >= 60000) {
            g_last_probe_ms = tp_now_ms();
            if (!mcp_probe(&g_mcp)) {
                bridge_journalf("leg C probe failed: the tool leg is down; chat continues tool-less");
                if (g_chat.up) send_hello();
            }
        }
        struct timespec ts = { 0, 50 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }

    bridge_journalf("bridge stop requested; closing both legs");
    driver_shutdown_all();
    rendezvous_stop();
    chat_leg_close(&g_chat);
    mcp_leg_close(&g_mcp);
    bridge_journalf("bridge stopped");
    return 0;
}
