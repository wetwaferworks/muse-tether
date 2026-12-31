/* chatd.c - see chatd.h. The frame core (config, auth, relay,
 * status, peer, ping) is transport-free so tests/test_chatd.c
 * drives it directly; the socket/stdio runner below it follows
 * server/listener.c's discipline: runtime-found 100.64.0.0/10
 * bind, refusal in code of 0.0.0.0 and non-tailnet binds, one
 * client at a time, constant-time token compare, journaled
 * auth failures without values.
 *
 * Platform split: POSIX sockets + pthread on Linux, Winsock +
 * CreateThread on Windows. Windows link libraries (the
 * coordinator's build files): ws2_32, iphlpapi.
 */
#ifndef _WIN32
#define _GNU_SOURCE /* getifaddrs under -std=c17 */
#endif
#include "chatd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
typedef SOCKET SockFd;
#define INVALID_SOCK INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
typedef int SockFd;
#define INVALID_SOCK (-1)
#endif

/* ---------- small helpers ---------- */

static void copy_str(char *dst, size_t dst_len, const char *src) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void join_path(char *out, size_t out_len, const char *dir,
                      const char *name) {
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    size_t need_sep = !(dlen && dir[dlen - 1] == sep);
    if (out_len == 0) return;
    if (dlen + need_sep + nlen >= out_len) {
        /* Never use a truncated path for a different file. */
        out[0] = '\0';
        return;
    }
    memcpy(out, dir, dlen);
    if (need_sep) out[dlen++] = sep;
    memcpy(out + dlen, name, nlen + 1);
}

static void journal(Chatd *d, const char *args, const char *result) {
    tether_journal(&d->cfg, "chatd", args, result);
}

static void set_detail(Chatd *d, const char *detail) {
    copy_str(d->detail, sizeof d->detail, detail);
}

int chatd_token_equal(const char *attempt, const char *expected) {
    size_t alen = attempt ? strlen(attempt) : 0;
    size_t elen = expected ? strlen(expected) : 0;
    size_t n = alen > elen ? alen : elen;
    unsigned int diff = (alen != elen) ? 1u : 0u;
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char a = alen ? (unsigned char)attempt[i % alen] : 0;
        unsigned char e = elen ? (unsigned char)expected[i % elen] : 0;
        diff |= (unsigned int)(a ^ e);
    }
    return diff == 0 && elen > 0;
}

/* ---------- init and token file (section 4.2) ---------- */

void chatd_init(Chatd *d, const char *data_dir) {
    memset(d, 0, sizeof *d);
    copy_str(d->cfg.data_dir, sizeof d->cfg.data_dir,
             data_dir ? data_dir : ".");
    join_path(d->cfg.journal_path, sizeof d->cfg.journal_path,
              d->cfg.data_dir, "tether.journal");
    join_path(d->cfg.stop_path, sizeof d->cfg.stop_path,
              d->cfg.data_dir, "tether.stop");
    join_path(d->token_path, sizeof d->token_path, d->cfg.data_dir,
              "chat-token.txt");
    d->chat_port = CHATD_DEFAULT_PORT;
    d->tools_count = -1;
    copy_str(d->bridge, sizeof d->bridge, CHATD_BRIDGE_WAITING);
    copy_str(d->tools_leg, sizeof d->tools_leg, "down");
    set_detail(d, "waiting for the bench endpoint");
}

void chatd_init_from_config(Chatd *d, const TetherConfig *cfg) {
    const char *dir = cfg ? cfg->data_dir : ".";
    chatd_init(d, dir);
    if (cfg) d->cfg = *cfg;
    join_path(d->token_path, sizeof d->token_path, d->cfg.data_dir,
              "chat-token.txt");
}

int chatd_load_token(Chatd *d) {
    d->has_token = 0;
    d->expected_token[0] = '\0';
    FILE *f = fopen(d->token_path, "r");
    if (!f) return 0;
    char line[CHATD_TOKEN_MAX + 64];
    char *got = fgets(line, sizeof line, f);
    fclose(f);
    if (!got) return 0;
    line[strcspn(line, "\r\n")] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strlen(p);
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\t')) p[--n] = '\0';
    if (n == 0 || n >= sizeof d->expected_token) return 0;
    memcpy(d->expected_token, p, n + 1);
    d->has_token = 1;
    return 1;
}

int chatd_persist_token(Chatd *d, const char *token) {
    if (!token || !*token || strlen(token) >= sizeof d->expected_token)
        return 0;
    FILE *f = fopen(d->token_path, "w");
    if (!f) return 0;
    fprintf(f, "%s\n", token);
    fclose(f);
#ifndef _WIN32
    chmod(d->token_path, 0600); /* owner-only where the OS offers it */
#endif
    copy_str(d->expected_token, sizeof d->expected_token, token);
    d->has_token = 1;
    /* The value is never journaled: type and fact only. */
    journal(d, "chat token", "persisted from chat/config");
    return 1;
}

int chatd_can_listen(const Chatd *d) {
    return d->has_token && d->chat_port > 0 && d->chat_port < 65536;
}

int chatd_kill_switch_engaged(const Chatd *d) {
    return tether_kill_switch_engaged(&d->cfg);
}

/* ---------- frame building ---------- */

void chatd_build_status(const Chatd *d, char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/status\",\"bridge\":");
    sb_put_json_string(&sb, d->bridge);
    sb_puts(&sb, ",\"endpoint_id\":");
    sb_put_json_string(&sb, d->endpoint_id);
    sb_printf(&sb, ",\"driver_configured\":%s",
              d->driver_configured ? "true" : "false");
    /* Coordinator integration (Phase 3): the hello's driver
     * mode/class and tool count ride the status frame so the
     * app's READY text can name them (CHAT-SPAN 4.4 state 8),
     * which the App crew's note showed was otherwise
     * unimplementable. Fields are present only when the bridge
     * has said them; consumers ignore what they do not know. */
    if (d->driver_mode[0]) {
        sb_puts(&sb, ",\"driver_mode\":");
        sb_put_json_string(&sb, d->driver_mode);
    }
    if (d->driver_class[0]) {
        sb_puts(&sb, ",\"driver_class\":");
        sb_put_json_string(&sb, d->driver_class);
    }
    if (d->tools_count >= 0)
        sb_printf(&sb, ",\"tools_count\":%ld", d->tools_count);
    sb_puts(&sb, ",\"tools_leg\":");
    sb_put_json_string(&sb, d->tools_leg);
    sb_puts(&sb, ",\"detail\":");
    sb_put_json_string(&sb, d->detail);
    sb_puts(&sb, "}");
    if (sb.buf) {
        copy_str(out, out_len, sb.buf);
    } else {
        out[0] = '\0';
    }
    sb_free(&sb);
}

void chatd_build_peer(const char *app_state, char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/peer\",\"app\":");
    sb_put_json_string(&sb, app_state ? app_state : "gone");
    sb_puts(&sb, "}");
    if (sb.buf) copy_str(out, out_len, sb.buf);
    else out[0] = '\0';
    sb_free(&sb);
}

static void emit_status(Chatd *d, ChatdEmit emit, void *ctx) {
    if (!emit) return;
    char frame[1024];
    chatd_build_status(d, frame, sizeof frame);
    emit(ctx, frame);
}

static void emit_error(ChatdEmit emit, void *ctx, const char *code,
                       const char *text) {
    if (!emit) return;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/error\",\"code\":");
    sb_put_json_string(&sb, code);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text);
    sb_puts(&sb, "}");
    if (sb.buf) emit(ctx, sb.buf);
    sb_free(&sb);
}

/* Serialize a JSON id back out (mirrors listener.c). */
static void sb_put_id(StrBuf *sb, const Json *id) {
    if (!id || id->type == JSON_NULL) {
        sb_puts(sb, "null");
    } else if (id->type == JSON_STRING) {
        sb_put_json_string(sb, id->string);
    } else if (id->type == JSON_NUMBER) {
        double v = id->number;
        if (v >= -9007199254740992.0 && v <= 9007199254740992.0 &&
            v == (double)(long long)v)
            sb_printf(sb, "%lld", (long long)v);
        else
            sb_printf(sb, "%.17g", v);
    } else {
        sb_puts(sb, "null");
    }
}

static void emit_pong(const Json *req, ChatdEmit emit, void *ctx) {
    if (!emit) return;
    const Json *id = req ? json_get(req, "id") : NULL;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/pong\",\"id\":");
    sb_put_id(&sb, id);
    sb_puts(&sb, "}");
    if (sb.buf) emit(ctx, sb.buf);
    sb_free(&sb);
}

/* Known relayable chat/1 types (section 3). Anything else is
 * unknown_type; chat/status and chat/peer are chatd's own and
 * are never relayed; chat/config is Leg A only. */
static int is_relay_type(const char *type) {
    static const char *const types[] = {
        "chat/turn", "chat/turn_ack", "chat/chunk", "chat/done",
        "chat/activity", "chat/tool_call", "chat/tool_result",
        "chat/stop", "chat/error",
    };
    size_t i;
    for (i = 0; i < sizeof types / sizeof types[0]; i++)
        if (strcmp(type, types[i]) == 0) return 1;
    return 0;
}

/* Parse and return the frame type, or NULL (frame freed by the
 * caller through *keep). */
static Json *parse_frame(const char *line, const char **type_out) {
    char err[128];
    Json *frame = json_parse(line, err, sizeof err);
    if (!frame) return NULL;
    *type_out = json_get_string(frame, "type", NULL);
    return frame;
}

/* ---------- Leg A handling ---------- */

/* Handle chat/config: port, optional remote_host, and an
 * optional rotated chat_token (persisted, never journaled). */
static void handle_config(Chatd *d, const Json *frame) {
    double port = json_get_number(frame, "chat_port", 0);
    if (port > 0 && port < 65536) d->chat_port = (int)port;
    const char *host = json_get_string(frame, "remote_host", NULL);
    if (host) copy_str(d->remote_host, sizeof d->remote_host, host);
    const char *token = json_get_string(frame, "chat_token", NULL);
    if (token && *token) chatd_persist_token(d, token);
    d->configured = 1;
    char note[96];
    snprintf(note, sizeof note, "port %d", d->chat_port);
    journal(d, "config", note);
}

int chatd_handle_app_line(Chatd *d, const char *line,
                          ChatdEmit emit_app, void *app_ctx,
                          ChatdEmit emit_bridge, void *bridge_ctx) {
    if (!line) return 0;
    if (strlen(line) > CHATD_LINE_MAX) {
        journal(d, "relay error", "line_too_long from app");
        emit_error(emit_app, app_ctx, "line_too_long",
                   "frame exceeds the 1 MiB line limit");
        return 0;
    }
    const char *type = NULL;
    Json *frame = parse_frame(line, &type);
    if (!frame || !type) {
        json_free(frame);
        journal(d, "relay error", "bad_frame from app");
        emit_error(emit_app, app_ctx, "bad_frame",
                   "frame is not a chat/1 JSON object with a type");
        return 0;
    }
    int relayed = 0;
    if (strcmp(type, "chat/config") == 0) {
        handle_config(d, frame);
    } else if (strcmp(type, "chat/hello") == 0) {
        emit_status(d, emit_app, app_ctx);
    } else if (strcmp(type, "chat/ping") == 0) {
        emit_pong(frame, emit_app, app_ctx);
    } else if (strcmp(type, "chat/status") == 0 ||
               strcmp(type, "chat/peer") == 0 ||
               strcmp(type, "chat/auth") == 0) {
        /* chatd's own / Leg B's frames: never relayed from Leg A. */
        journal(d, "relay error", "frame type not relayed from app");
    } else if (!is_relay_type(type)) {
        emit_error(emit_app, app_ctx, "unknown_type",
                   "unknown frame type");
    } else if (!d->leg_b_authenticated || !emit_bridge) {
        /* Relay only after Leg B auth (section 3.3). The frame
         * is dropped, not queued: the app renders endpoint state
         * from chat/status and decides whether to resend. */
        journal(d, "relay", "dropped: bridge not authenticated");
        emit_error(emit_app, app_ctx, "auth_required",
                   "the bench endpoint is not connected");
    } else {
        emit_bridge(bridge_ctx, line); /* unchanged */
        relayed = 1;
    }
    json_free(frame);
    return relayed;
}

/* ---------- Leg B auth (section 3.3) ---------- */

int chatd_authenticate_bridge_line(Chatd *d, const char *line,
                                   ChatdEmit emit_app, void *app_ctx,
                                   ChatdEmit emit_bridge,
                                   void *bridge_ctx) {
    const char *type = NULL;
    Json *frame = line ? parse_frame(line, &type) : NULL;
    const Json *id = frame ? json_get(frame, "id") : NULL;
    const char *token =
        frame ? json_get_string(frame, "token", NULL) : NULL;
    int ok = frame && type && strcmp(type, "chat/auth") == 0 && token &&
             d->has_token &&
             chatd_token_equal(token, d->expected_token);

    /* The result frame carries the outcome only, never a value. */
    if (emit_bridge) {
        StrBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "{\"v\":1,\"type\":\"chat/auth_result\",\"id\":");
        sb_put_id(&sb, id);
        if (ok) {
            sb_puts(&sb, ",\"ok\":true}");
        } else {
            sb_puts(&sb, ",\"ok\":false,\"error\":");
            sb_put_json_string(&sb, "auth refused");
            sb_puts(&sb, "}");
        }
        if (sb.buf) emit_bridge(bridge_ctx, sb.buf);
        sb_free(&sb);
    }
    json_free(frame);

    if (ok) {
        d->leg_b_authenticated = 1;
        copy_str(d->bridge, sizeof d->bridge, CHATD_BRIDGE_CONNECTED);
        set_detail(d, "endpoint connected");
        journal(d, "auth ok", "bridge authenticated");
        emit_status(d, emit_app, app_ctx);
        if (d->app_present && emit_bridge) {
            char peer[128];
            chatd_build_peer("present", peer, sizeof peer);
            emit_bridge(bridge_ctx, peer);
        }
        return 1;
    }
    /* Failure, or any other first line: journaled without the
     * attempted value, status injected, connection dropped by
     * the caller. */
    d->leg_b_authenticated = 0;
    copy_str(d->bridge, sizeof d->bridge, CHATD_BRIDGE_AUTH_REFUSED);
    set_detail(d, "the bench endpoint was refused "
                  "(chat pairing token mismatch)");
    journal(d, "auth failed", "connection dropped");
    emit_status(d, emit_app, app_ctx);
    return 0;
}

/* ---------- Leg B handling ---------- */

int chatd_handle_bridge_line(Chatd *d, const char *line,
                             ChatdEmit emit_app, void *app_ctx,
                             ChatdEmit emit_bridge, void *bridge_ctx) {
    if (!line) return 0;
    if (!d->leg_b_authenticated) {
        journal(d, "relay", "dropped: bridge frame before auth");
        emit_error(emit_bridge, bridge_ctx, "auth_required",
                   "chat/auth must be the first line");
        return 0;
    }
    if (strlen(line) > CHATD_LINE_MAX) {
        journal(d, "relay error", "line_too_long from bridge");
        emit_error(emit_bridge, bridge_ctx, "line_too_long",
                   "frame exceeds the 1 MiB line limit");
        return 0;
    }
    const char *type = NULL;
    Json *frame = parse_frame(line, &type);
    if (!frame || !type) {
        json_free(frame);
        journal(d, "relay error", "bad_frame from bridge");
        emit_error(emit_bridge, bridge_ctx, "bad_frame",
                   "frame is not a chat/1 JSON object with a type");
        return 0;
    }
    int relayed = 0;
    if (strcmp(type, "chat/hello") == 0) {
        const char *ep = json_get_string(frame, "endpoint_id", NULL);
        if (ep) copy_str(d->endpoint_id, sizeof d->endpoint_id, ep);
        const Json *driver = json_get(frame, "driver");
        if (driver && driver->type == JSON_OBJECT) {
            const Json *conf = json_get(driver, "configured");
            if (conf && conf->type == JSON_BOOL)
                d->driver_configured = conf->boolean;
            const char *mode = json_get_string(driver, "mode", NULL);
            if (mode) copy_str(d->driver_mode, sizeof d->driver_mode, mode);
            const char *cls = json_get_string(driver, "class", NULL);
            if (cls) copy_str(d->driver_class, sizeof d->driver_class, cls);
        }
        const Json *tools = json_get(frame, "tools");
        if (tools && tools->type == JSON_OBJECT) {
            const char *leg = json_get_string(tools, "leg", NULL);
            if (leg) copy_str(d->tools_leg, sizeof d->tools_leg, leg);
            double count = json_get_number(tools, "count", -1);
            if (count >= 0) d->tools_count = (long)count;
        }
        copy_str(d->bridge, sizeof d->bridge, CHATD_BRIDGE_CONNECTED);
        set_detail(d, d->driver_configured
                          ? "remote session ready"
                          : "endpoint connected, no agent driver "
                            "configured on the bench");
        journal(d, "hello", d->endpoint_id[0] ? d->endpoint_id : "-");
        emit_status(d, emit_app, app_ctx);
    } else if (strcmp(type, "chat/ping") == 0) {
        emit_pong(frame, emit_bridge, bridge_ctx);
    } else if (strcmp(type, "chat/status") == 0 ||
               strcmp(type, "chat/peer") == 0 ||
               strcmp(type, "chat/config") == 0) {
        /* chat/status is chatd-to-app only; it is never relayed
         * (section 3.4). peer/config do not travel this way. */
        journal(d, "relay error", "frame type not relayed from bridge");
    } else if (!is_relay_type(type)) {
        emit_error(emit_bridge, bridge_ctx, "unknown_type",
                   "unknown frame type");
    } else if (emit_app) {
        emit_app(app_ctx, line); /* unchanged */
        relayed = 1;
    }
    json_free(frame);
    return relayed;
}

void chatd_bridge_disconnected(Chatd *d, ChatdEmit emit_app,
                               void *app_ctx) {
    if (!d->leg_b_authenticated) {
        /* Nothing was relaying: an unauthenticated drop changes
         * no state (an auth_refused status, when that is what
         * just happened, stands for the app to render), and a
         * second call after a kill-switch close is a no-op. */
        return;
    }
    d->leg_b_authenticated = 0;
    copy_str(d->bridge, sizeof d->bridge, CHATD_BRIDGE_GONE);
    d->endpoint_id[0] = '\0';
    d->driver_configured = 0;
    d->driver_mode[0] = '\0';
    d->driver_class[0] = '\0';
    d->tools_count = -1;
    copy_str(d->tools_leg, sizeof d->tools_leg, "down");
    set_detail(d, "bridge: gone");
    journal(d, "disconnect", "bridge: gone");
    emit_status(d, emit_app, app_ctx);
}

int chatd_check_kill_switch(Chatd *d, ChatdEmit emit_app,
                            void *app_ctx) {
    if (!chatd_kill_switch_engaged(d)) return 0;
    if (d->leg_b_authenticated) {
        journal(d, "kill switch", "closing Leg B at frame boundary");
        chatd_bridge_disconnected(d, emit_app, app_ctx);
        return 1;
    }
    return 0;
}

/* ---------- bind resolution (section 3.2) ---------- */

static int ipv4_is_tailnet(unsigned long host_order) {
    return (host_order & 0xFFC00000UL) == 0x64400000UL;
}

static int parse_ipv4(const char *text, unsigned long *out) {
    struct in_addr a;
    if (!text || inet_pton(AF_INET, text, &a) != 1) return 0;
    *out = (unsigned long)ntohl(a.s_addr);
    return 1;
}

static void format_ipv4(unsigned long host_order, char *out,
                        size_t out_len) {
    struct in_addr a;
    a.s_addr = htonl((unsigned long)host_order);
    if (!inet_ntop(AF_INET, &a, out, (socklen_t)out_len))
        snprintf(out, out_len, "?");
}

#ifdef _WIN32
static int adapter_is_tailscale(const IP_ADAPTER_ADDRESSES *ad) {
    if (ad->OperStatus != IfOperStatusUp) return 0;
    return (ad->FriendlyName && wcsstr(ad->FriendlyName, L"Tailscale")) ||
           (ad->Description && wcsstr(ad->Description, L"Tailscale"));
}

#endif
static int find_tailnet_addr(unsigned long *out) {
#ifdef _WIN32
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                  GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 16384;
    IP_ADAPTER_ADDRESSES *addrs = (IP_ADAPTER_ADDRESSES *)malloc(size);
    if (!addrs) return 0;
    ULONG rc = GetAdaptersAddresses(AF_INET, flags, NULL, addrs, &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        free(addrs);
        addrs = (IP_ADAPTER_ADDRESSES *)malloc(size);
        if (!addrs) return 0;
        rc = GetAdaptersAddresses(AF_INET, flags, NULL, addrs, &size);
    }
    int found = 0;
    if (rc == NO_ERROR) {
        /* Prefer the active Tailscale adapter: other networks can
         * also use 100.64.0.0/10. Keep the previous fallback for
         * renamed or otherwise unrecognized Tailscale interfaces. */
        for (int pass = 0; pass < 2 && !found; pass++) {
            for (IP_ADAPTER_ADDRESSES *ad = addrs; ad && !found; ad = ad->Next) {
                if (pass == 0 && !adapter_is_tailscale(ad)) continue;
                for (IP_ADAPTER_UNICAST_ADDRESS *u = ad->FirstUnicastAddress;
                     u; u = u->Next) {
                    struct sockaddr_in *sin =
                        (struct sockaddr_in *)u->Address.lpSockaddr;
                    if (!sin || sin->sin_family != AF_INET) continue;
                    unsigned long ip =
                        (unsigned long)ntohl(sin->sin_addr.s_addr);
                    if (ipv4_is_tailnet(ip)) {
                        *out = ip;
                        found = 1;
                        break;
                    }
                }
            }
        }
    }
    free(addrs);
    return found;
#else
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) return 0;
    int found = 0;
    for (int pass = 0; pass < 2 && !found; pass++) {
        for (struct ifaddrs *it = list; it; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET)
                continue;
            if (pass == 0 &&
                (!it->ifa_name ||
                 strncmp(it->ifa_name, "tailscale", 9) != 0 ||
                 !(it->ifa_flags & IFF_UP)))
                continue;
            struct sockaddr_in *sin = (struct sockaddr_in *)it->ifa_addr;
            unsigned long ip = (unsigned long)ntohl(sin->sin_addr.s_addr);
            if (ipv4_is_tailnet(ip)) {
                *out = ip;
                found = 1;
                break;
            }
        }
    }
    freeifaddrs(list);
    return found;
#endif
}

int chatd_resolve_bind(Chatd *d, char *out, size_t out_len,
                       int *used_hook) {
    if (used_hook) *used_hook = 0;
    const char *env_addr = getenv("MUSE_TETHER_CHATD_ADDR");
    if (env_addr && *env_addr) {
        unsigned long ip = 0;
        if (!parse_ipv4(env_addr, &ip) || ip == 0) {
            snprintf(out, out_len,
                     "MUSE_TETHER_CHATD_ADDR is not a usable IPv4 "
                     "address");
            return 0;
        }
        if (used_hook) *used_hook = 1;
        format_ipv4(ip, out, out_len);
        return 1;
    }
    unsigned long ip = 0;
    if (!find_tailnet_addr(&ip) || !ipv4_is_tailnet(ip) || ip == 0) {
        snprintf(out, out_len,
                 "no Tailscale address (100.64.0.0/10) on any "
                 "interface");
        return 0;
    }
    format_ipv4(ip, out, out_len);
    if (d->remote_host[0] &&
        strcmp(d->remote_host, out) != 0) {
        snprintf(out, out_len,
                 "configured remote_host is not this machine's "
                 "tailnet address");
        return 0;
    }
    return 1;
}

/* ---------- runner: Leg A stdio + Leg B listener ---------- */

#ifdef _WIN32
static CRITICAL_SECTION g_out_lock;
static CRITICAL_SECTION g_sock_lock;
static int g_locks_ready = 0;
#define LOCK_OUT() EnterCriticalSection(&g_out_lock)
#define UNLOCK_OUT() LeaveCriticalSection(&g_out_lock)
#define LOCK_SOCK() EnterCriticalSection(&g_sock_lock)
#define UNLOCK_SOCK() LeaveCriticalSection(&g_sock_lock)
#else
static pthread_mutex_t g_out_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_sock_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK_OUT() pthread_mutex_lock(&g_out_lock)
#define UNLOCK_OUT() pthread_mutex_unlock(&g_out_lock)
#define LOCK_SOCK() pthread_mutex_lock(&g_sock_lock)
#define UNLOCK_SOCK() pthread_mutex_unlock(&g_sock_lock)
#endif

static Chatd *g_d = NULL;
static volatile int g_running = 0;
static SockFd g_listen_sock = INVALID_SOCK;
static SockFd g_client_sock = INVALID_SOCK;
static int g_listener_started = 0;
#ifdef _WIN32
static HANDLE g_thread = NULL;
static int g_wsa_started = 0;
#else
static pthread_t g_thread;
static int g_thread_started = 0;
#endif

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static void close_sock(SockFd s) {
    if (s == INVALID_SOCK) return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static int send_all(SockFd s, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int n = send(s, data + sent, (int)(len - sent), 0);
#else
        ssize_t n = send(s, data + sent, len - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) return 0;
        sent += (size_t)n;
    }
    return 1;
}

/* Leg A sink: one frame plus '\n' on stdout, flushed. */
static void emit_app_stdout(void *ctx, const char *line) {
    (void)ctx;
    LOCK_OUT();
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    UNLOCK_OUT();
}

/* Leg B sink: one frame plus '\n' on the current client socket.
 * Frames for a not-yet-connected bridge are dropped by design. */
static void emit_bridge_socket(void *ctx, const char *line) {
    (void)ctx;
    LOCK_SOCK();
    SockFd s = g_client_sock;
    if (s != INVALID_SOCK) {
        send_all(s, line, strlen(line));
        send_all(s, "\n", 1);
    }
    UNLOCK_SOCK();
}

/* Line readers. A line over CHATD_LINE_MAX is consumed to its
 * newline, reported via *too_long, and returned as an empty
 * marker the caller drops (the connection stays up, 3.1). */
typedef struct {
    SockFd sock;
    char buf[4096];
    size_t pos;
    size_t len;
    int eof;
    char *pending;
    size_t pending_cap;
    size_t pending_len;
    int pending_overflow;
} SockReader;

/* Returns: 1 = line ready (malloc'd, no terminator), 0 = timeout
 * (poll again), -1 = end of stream. */
static int reader_line_poll(SockReader *r, char **out_line,
                            int *too_long) {
    *out_line = NULL;
    *too_long = 0;
    size_t cap = 4096, len = 0;
    int overflow = 0;
    char *out = r->pending;
    if (out) {
        cap = r->pending_cap;
        len = r->pending_len;
        overflow = r->pending_overflow;
        r->pending = NULL;
    } else {
        out = (char *)malloc(cap);
    }
    if (!out) return -1;
    for (;;) {
        if (r->pos >= r->len) {
            if (r->eof) break;
            fd_set rfds;
            FD_ZERO(&rfds);
#ifdef _WIN32
            FD_SET((SOCKET)r->sock, &rfds);
#else
            FD_SET(r->sock, &rfds);
#endif
            struct timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = 200 * 1000;
            int ready = select((int)(r->sock + 1), &rfds, NULL,
                               NULL, &tv);
            if (ready == 0) {
                if (len > 0 || overflow) {
                    /* Keep a fragmented frame until the rest arrives. */
                    r->pending = out;
                    r->pending_cap = cap;
                    r->pending_len = len;
                    r->pending_overflow = overflow;
                } else {
                    free(out);
                }
                return 0; /* timeout: caller checks switches */
            }
            if (ready < 0) {
                r->eof = 1;
                break;
            }
#ifdef _WIN32
            int n = recv(r->sock, r->buf, (int)sizeof r->buf, 0);
#else
            ssize_t n = recv(r->sock, r->buf, sizeof r->buf, 0);
#endif
            if (n <= 0) {
                r->eof = 1;
                break;
            }
            r->pos = 0;
            r->len = (size_t)n;
        }
        while (r->pos < r->len) {
            char c = r->buf[r->pos++];
            if (c == '\n') {
                if (len && out[len - 1] == '\r') len--;
                out[len] = '\0';
                *too_long = overflow;
                *out_line = out;
                return 1;
            }
            if (len >= CHATD_LINE_MAX) {
                overflow = 1;
                continue; /* consume to the newline, keep nothing */
            }
            if (len + 2 > cap) {
                cap *= 2;
                char *next = (char *)realloc(out, cap);
                if (!next) {
                    free(out);
                    return -1;
                }
                out = next;
            }
            out[len++] = c;
        }
    }
    if (len == 0 && !overflow) {
        free(out);
        return -1;
    }
    if (out[len - 1] == '\r') len--;
    out[len] = '\0';
    *too_long = overflow;
    *out_line = out;
    return 1;
}

static char *read_line_file(FILE *in, int *too_long) {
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
        if (len >= CHATD_LINE_MAX) {
            overflow = 1;
            continue;
        }
        if (len + 2 > cap) {
            cap *= 2;
            char *next = (char *)realloc(buf, cap);
            if (!next) {
                free(buf);
                return NULL;
            }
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

/* Serve one Leg B connection: auth first line, then relay until
 * EOF, the kill switch, or shutdown. */
static void serve_client(Chatd *d, SockFd client, const char *peer) {
    journal(d, "connect", peer);
    LOCK_SOCK();
    g_client_sock = client;
    UNLOCK_SOCK();
    SockReader reader;
    memset(&reader, 0, sizeof reader);
    reader.sock = client;

    int authed = 0;
    int done = 0;
    while (!done && g_running) {
        char *line = NULL;
        int too_long = 0;
        int rc = reader_line_poll(&reader, &line, &too_long);
        if (rc == 0) {
            if (chatd_check_kill_switch(d, emit_app_stdout, NULL))
                done = 1;
            continue;
        }
        if (rc < 0) break;
        if (too_long) {
            journal(d, "relay error", "line_too_long from bridge");
            emit_error(emit_bridge_socket, NULL, "line_too_long",
                       "frame exceeds the 1 MiB line limit");
            free(line);
            continue;
        }
        if (!authed) {
            authed = chatd_authenticate_bridge_line(
                d, line, emit_app_stdout, NULL, emit_bridge_socket,
                NULL);
            free(line);
            if (!authed) break; /* refused: drop the connection */
            continue;
        }
        if (line[0] != '\0')
            chatd_handle_bridge_line(d, line, emit_app_stdout, NULL,
                                     emit_bridge_socket, NULL);
        free(line);
        if (chatd_check_kill_switch(d, emit_app_stdout, NULL))
            done = 1; /* closed at the frame boundary */
    }
    free(reader.pending);
    LOCK_SOCK();
    if (g_client_sock == client) g_client_sock = INVALID_SOCK;
    UNLOCK_SOCK();
    chatd_bridge_disconnected(d, emit_app_stdout, NULL);
}

static void listener_loop(void) {
    Chatd *d = g_d;
    while (g_running) {
        if (chatd_kill_switch_engaged(d)) {
            sleep_ms(100); /* refuse new Leg B connections */
            continue;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
#ifdef _WIN32
        FD_SET((SOCKET)g_listen_sock, &rfds);
#else
        FD_SET(g_listen_sock, &rfds);
#endif
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200 * 1000;
        int ready = select((int)(g_listen_sock + 1), &rfds, NULL,
                           NULL, &tv);
        if (!g_running) break;
        if (ready <= 0) continue;
        struct sockaddr_in peer_addr;
#ifdef _WIN32
        int plen = (int)sizeof peer_addr;
#else
        socklen_t plen = (socklen_t)sizeof peer_addr;
#endif
        SockFd client = accept(g_listen_sock,
                               (struct sockaddr *)&peer_addr, &plen);
        if (client == INVALID_SOCK) continue;
        char peer[64];
        format_ipv4((unsigned long)ntohl(peer_addr.sin_addr.s_addr),
                    peer, sizeof peer);
        serve_client(d, client, peer);
        close_sock(client);
    }
}

#ifdef _WIN32
static DWORD WINAPI listener_thread(LPVOID arg) {
    (void)arg;
    listener_loop();
    return 0;
}
#else
static void *listener_thread(void *arg) {
    (void)arg;
    listener_loop();
    return NULL;
}
#endif

/* Bind and start the listener thread. Journals the outcome;
 * on refusal a chat/status carries the plain reason to the app. */
static int start_listener(Chatd *d) {
    if (g_listener_started) return 1;
    if (!chatd_can_listen(d)) {
        journal(d, "start refused",
                "no chat pairing token configured");
        set_detail(d, "no chat pairing token is configured");
        copy_str(d->bridge, sizeof d->bridge, CHATD_BRIDGE_WAITING);
        emit_status(d, emit_app_stdout, NULL);
        return 0;
    }
    char bind_text[256];
    int used_hook = 0;
    if (!chatd_resolve_bind(d, bind_text, sizeof bind_text,
                            &used_hook)) {
        journal(d, "start refused", bind_text);
        set_detail(d, bind_text);
        emit_status(d, emit_app_stdout, NULL);
        return 0;
    }
    unsigned long bind_ip = 0;
    parse_ipv4(bind_text, &bind_ip);
    if (used_hook) {
        char note[300];
        snprintf(note, sizeof note,
                 "MUSE_TETHER_CHATD_ADDR override in use: %s",
                 bind_text);
        journal(d, "bind override", note);
    }
#ifdef _WIN32
    if (!g_wsa_started) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            journal(d, "start refused", "WSAStartup failed");
            return 0;
        }
        g_wsa_started = 1;
    }
#endif
    SockFd s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCK) {
        journal(d, "start refused", "socket creation failed");
        return 0;
    }
    {
        int on = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on,
                   (socklen_t)sizeof on);
    }
    {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl((unsigned long)bind_ip);
        addr.sin_port = htons((unsigned short)d->chat_port);
        if (bind(s, (struct sockaddr *)&addr,
                 (socklen_t)sizeof addr) != 0) {
            journal(d, "start refused", "bind failed");
            close_sock(s);
            return 0;
        }
    }
    if (listen(s, 8) != 0) {
        journal(d, "start refused", "listen failed");
        close_sock(s);
        return 0;
    }
    g_listen_sock = s;
    g_running = 1;
    g_listener_started = 1;
#ifdef _WIN32
    g_thread = CreateThread(NULL, 0, listener_thread, NULL, 0, NULL);
    if (!g_thread) {
        g_running = 0;
        g_listener_started = 0;
        g_listen_sock = INVALID_SOCK;
        close_sock(s);
        journal(d, "start refused", "listener thread creation failed");
        return 0;
    }
#else
    if (pthread_create(&g_thread, NULL, listener_thread, NULL) != 0) {
        g_running = 0;
        g_listener_started = 0;
        g_listen_sock = INVALID_SOCK;
        close_sock(s);
        journal(d, "start refused", "listener thread creation failed");
        return 0;
    }
    g_thread_started = 1;
#endif
    {
        char note[300];
        snprintf(note, sizeof note, "%s:%d", bind_text, d->chat_port);
        journal(d, "listening", note);
    }
    emit_status(d, emit_app_stdout, NULL);
    return 1;
}

static void stop_listener(void) {
    if (!g_listener_started) return;
    g_running = 0;
    LOCK_SOCK();
    SockFd client = g_client_sock;
    UNLOCK_SOCK();
    if (client != INVALID_SOCK) {
#ifdef _WIN32
        shutdown(client, SD_BOTH);
#else
        shutdown(client, SHUT_RDWR);
#endif
    }
    if (g_listen_sock != INVALID_SOCK) {
#ifdef _WIN32
        shutdown(g_listen_sock, SD_BOTH);
#else
        shutdown(g_listen_sock, SHUT_RDWR);
#endif
        close_sock(g_listen_sock);
        g_listen_sock = INVALID_SOCK;
    }
#ifdef _WIN32
    if (g_thread) {
        WaitForSingleObject(g_thread, 5000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    if (g_wsa_started) {
        WSACleanup();
        g_wsa_started = 0;
    }
#else
    if (g_thread_started) {
        pthread_join(g_thread, NULL);
        g_thread_started = 0;
    }
#endif
    g_listener_started = 0;
}

int chatd_run(Chatd *d) {
#ifdef _WIN32
    if (!g_locks_ready) {
        InitializeCriticalSection(&g_out_lock);
        InitializeCriticalSection(&g_sock_lock);
        g_locks_ready = 1;
    }
#endif
    g_d = d;
    d->app_present = 1;
    journal(d, "start", "tether-chatd Leg A attached");
    int too_long = 0;
    char *line;
    int started = 0;
    while ((line = read_line_file(stdin, &too_long)) != NULL) {
        if (!started) {
            /* The first Leg A frame (chat/config per section 3.4)
             * is handled first so its port/token govern the
             * bind; the listener then starts exactly once. */
            if (!too_long && line[0] != '\0')
                chatd_handle_app_line(d, line, emit_app_stdout, NULL,
                                      emit_bridge_socket, NULL);
            free(line);
            start_listener(d);
            started = 1;
            continue;
        }
        if (too_long) {
            journal(d, "relay error", "line_too_long from app");
            emit_error(emit_app_stdout, NULL, "line_too_long",
                       "frame exceeds the 1 MiB line limit");
            free(line);
            continue;
        }
        if (line[0] != '\0')
            chatd_handle_app_line(d, line, emit_app_stdout, NULL,
                                  emit_bridge_socket, NULL);
        free(line);
    }
    /* The app closed its stdio: Leg A is gone. Tell a connected
     * bridge, then exit (section 2.2). */
    d->app_present = 0;
    if (d->leg_b_authenticated) {
        char peer[128];
        chatd_build_peer("gone", peer, sizeof peer);
        emit_bridge_socket(NULL, peer);
    }
    stop_listener();
    journal(d, "stop", "stdio closed");
    return 0;
}
