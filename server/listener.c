/* listener.c - Muse Tether tailnet listener (docs/PHASE2.md
 * section 4). One thread serves one authenticated client at a
 * time over a TCP socket bound ONLY to the machine's Tailscale
 * IPv4 address (100.64.0.0/10), or to the address named by the
 * MUSE_TETHER_LISTEN_ADDR test hook. It never binds 0.0.0.0.
 *
 * Framing is the same newline-delimited JSON-RPC as stdio. The
 * first line on a connection must be the tether/auth pairing
 * handshake or a tether/pair short-code request (server/
 * pairing.c); until one of them succeeds, nothing is
 * dispatched. After auth, lines go through tether_dispatch_line
 * with origin "tailnet", sharing the stdio path's gate and
 * journal.
 *
 * The pairing token is compared in constant time and is never
 * journaled, echoed, or logged in any form. The short code and
 * the credentials it mints are handled to the same standard
 * (see pairing.h).
 *
 * Sessions are bounded (the 2026-12-29 wedge fix; see the
 * session-bounds block below): because this one thread serves
 * one client inline, an accepted socket whose peer vanishes
 * without a close ever arriving would otherwise park the thread
 * in recv forever and every later connection's auth would go
 * unread. The accepted socket therefore carries TCP keepalive
 * plus send/receive timeouts, and a session that produces no
 * line within the idle bound (a protocol ping counts: dispatch
 * answers it on this same thread) is reaped, journaled, and the
 * slot freed for the next client.
 *
 * Platform split: POSIX sockets + pthread on Linux, Winsock +
 * CreateThread on Windows. Windows link libraries (the
 * coordinator's build files): ws2_32, iphlpapi. */
#ifndef _WIN32
#define _GNU_SOURCE /* getifaddrs under -std=c17 */
#endif
#include "listener.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dispatch.h"
#include "json.h"
#include "pairing.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <mstcpip.h> /* tcp_keepalive + SIO_KEEPALIVE_VALS */
#include <windows.h>
typedef SOCKET SockFd;
#define INVALID_SOCK INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
typedef int SockFd;
#define INVALID_SOCK (-1)
#endif

/* ---------- shared state (status is read from other threads) ---------- */

#ifdef _WIN32
static SRWLOCK g_lock = SRWLOCK_INIT;
#define LOCK_EX() AcquireSRWLockExclusive(&g_lock)
#define LOCK_SH() AcquireSRWLockShared(&g_lock)
#define UNLOCK_EX() ReleaseSRWLockExclusive(&g_lock)
#define UNLOCK_SH() ReleaseSRWLockShared(&g_lock)
#else
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK_EX() pthread_mutex_lock(&g_lock)
#define LOCK_SH() pthread_mutex_lock(&g_lock)
#define UNLOCK_EX() pthread_mutex_unlock(&g_lock)
#define UNLOCK_SH() pthread_mutex_unlock(&g_lock)
#endif

static TetherConfig *g_cfg = NULL;
static volatile int g_running = 0;
static SockFd g_listen_sock = INVALID_SOCK;
static SockFd g_active_client = INVALID_SOCK;
static char g_bind_addr[64] = "";
static int g_port = 0;
static char g_peer[64] = ""; /* nonempty while a client is connected */
static int g_authed = 0;     /* the current peer passed auth (under g_lock) */

/* ---------- session bounds (the 2026-12-29 wedge fix) ----------
 *
 * The bench keepalive shape JD asked for is a ping-pong on the
 * serving path itself: the client sends the protocol's ping
 * method (dispatch answers it on this thread, inside the
 * authenticated session) every 30 to 60 s. The server-side half
 * is that a session producing NO line at all, ping included,
 * inside the idle bound is declared dead and reaped: two missed
 * beats at the slowest cadence (60 s) is 120 s. Sessions sat
 * idle between job_status polls for seconds to minutes without
 * harm in the 2026-12-29 record, so a bound in minutes cannot
 * hurt healthy work... and the complete absence of any bound is
 * the convicted defect (TETHER-INVESTIGATION-2026-12-30.md).
 *
 * The auth line gets a shorter bound (30 s, the caller's own
 * auth deadline): a peer that connects and says nothing is not
 * mid-handshake. The short-code pairing wait is NOT bounded by
 * it: that wait peeks the socket only after select reports it
 * readable, and its own five-minute TTL governs.
 *
 * TCP keepalive is the second net, tuned to the same horizon:
 * probes begin after 60 s idle, repeat every 10 s, and the peer
 * is declared dead after 6 unanswered probes, so a half-open
 * connection whose close never arrives is also detected at the
 * TCP layer at about the two-minute mark even if bytes were
 * somehow still moving.
 *
 * MUSE_TETHER_SESSION_IDLE_SECONDS is a test hook in the
 * MUSE_TETHER_LISTEN_ADDR / MUSE_TETHER_PAIR_TTL_SECONDS idiom:
 * it shortens the idle bound so the reap can be smoke-tested
 * in seconds. It can only shorten within [1, 3600]; anything
 * else is ignored. */
#define SESSION_AUTH_TIMEOUT_MS 30000
#define SESSION_IDLE_TIMEOUT_DEFAULT_MS 120000
#define SESSION_SEND_TIMEOUT_MS 60000
#define SESSION_KEEPALIVE_IDLE_MS 60000
#define SESSION_KEEPALIVE_INTERVAL_MS 10000
#define SESSION_KEEPALIVE_COUNT 6

static int session_idle_timeout_ms(void) {
    const char *env = getenv("MUSE_TETHER_SESSION_IDLE_SECONDS");
    if (env && *env) {
        long v = strtol(env, NULL, 10);
        if (v >= 1 && v <= 3600) return (int)v * 1000;
    }
    return SESSION_IDLE_TIMEOUT_DEFAULT_MS;
}

static long long listener_now_ms(void) {
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000L;
#endif
}

#ifdef _WIN32
static HANDLE g_thread = NULL;
static int g_wsa_started = 0;
#else
static pthread_t g_thread;
static int g_thread_started = 0;
#endif

static void set_peer(const char *peer) {
    LOCK_EX();
    if (peer)
        snprintf(g_peer, sizeof g_peer, "%s", peer);
    else
        g_peer[0] = '\0';
    UNLOCK_EX();
}

static void set_authed(int authed) {
    LOCK_EX();
    g_authed = authed;
    UNLOCK_EX();
}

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

/* Bound one direction of the accepted socket. Windows socket
 * timeouts are DWORD milliseconds; POSIX takes a timeval. */
static void set_sock_timeout(SockFd s, int optname, int ms) {
#ifdef _WIN32
    DWORD v = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, optname, (const char *)&v,
               (socklen_t)sizeof v);
#else
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (long)(ms % 1000) * 1000L;
    setsockopt(s, SOL_SOCKET, optname, &tv, (socklen_t)sizeof tv);
#endif
}

/* Arm the accepted socket at connect time: TCP keepalive (with
 * the platform's tuning knobs where they exist) and the send
 * bound. The receive bound is staged by serve_client: the auth
 * bound until auth succeeds, the idle bound after. */
static void session_socket_arm(SockFd s) {
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&on,
               (socklen_t)sizeof on);
#ifdef _WIN32
    {
        struct tcp_keepalive ka;
        DWORD returned = 0;
        ka.onoff = 1;
        ka.keepalivetime = (ULONG)SESSION_KEEPALIVE_IDLE_MS;
        ka.keepaliveinterval = (ULONG)SESSION_KEEPALIVE_INTERVAL_MS;
        WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, (DWORD)sizeof ka,
                 NULL, 0, &returned, NULL, NULL);
    }
#else
#ifdef TCP_KEEPIDLE
    {
        int idle = SESSION_KEEPALIVE_IDLE_MS / 1000;
        setsockopt(s, IPPROTO_TCP, TCP_KEEPIDLE, &idle,
                   (socklen_t)sizeof idle);
    }
#endif
#ifdef TCP_KEEPINTVL
    {
        int intvl = SESSION_KEEPALIVE_INTERVAL_MS / 1000;
        setsockopt(s, IPPROTO_TCP, TCP_KEEPINTVL, &intvl,
                   (socklen_t)sizeof intvl);
    }
#endif
#ifdef TCP_KEEPCNT
    {
        int cnt = SESSION_KEEPALIVE_COUNT;
        setsockopt(s, IPPROTO_TCP, TCP_KEEPCNT, &cnt,
                   (socklen_t)sizeof cnt);
    }
#endif
#endif
    set_sock_timeout(s, SO_SNDTIMEO, SESSION_SEND_TIMEOUT_MS);
}

/* 1 when the last recv failed because its bound expired (as
 * opposed to an orderly EOF or a hard error). */
static int recv_was_timeout(void) {
#ifdef _WIN32
    return WSAGetLastError() == WSAETIMEDOUT;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

/* ---------- address selection ---------- */

static int ipv4_is_tailnet(unsigned long host_order) {
    /* 100.64.0.0/10 */
    return (host_order & 0xFFC00000UL) == 0x64400000UL;
}

/* Parse a dotted quad into host-order form. Returns 1 on success. */
static int parse_ipv4(const char *text, unsigned long *out) {
    struct in_addr a;
    if (!text || inet_pton(AF_INET, text, &a) != 1) return 0;
    *out = (unsigned long)ntohl(a.s_addr);
    return 1;
}

static void format_ipv4(unsigned long host_order, char *out, size_t out_len) {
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
/* Find this machine's Tailscale IPv4 address. Returns 1 and the
 * host-order address when an interface carries one. */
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

/* ---------- socket I/O ---------- */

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

/* Emit sink for dispatch: one response line plus '\n' on the wire. */
static void emit_socket(void *ctx, const char *line) {
    SockFd s = *(SockFd *)ctx;
    send_all(s, line, strlen(line));
    send_all(s, "\n", 1);
}

/* Buffered line reader over a socket. Returns a malloc'd line
 * without its terminator (a trailing '\r' is stripped), or NULL
 * at end of stream with nothing pending. A line over
 * TETHER_LINE_MAX is consumed to its newline and returned as a
 * capped prefix with r->too_long set; the caller answers with a
 * clean JSON-RPC error and never dispatches it (the chatd
 * pattern, server/chatd.c; code review 2026-12-13, Finding 2:
 * this reader previously grew without bound). */
typedef struct {
    SockFd sock;
    char buf[4096];
    size_t pos;
    size_t len;
    int eof;
    int too_long;
    int timed_out; /* the last recv's bound expired: the session
                    * is reaped, not merely closed */
} SockReader;

static char *reader_line(SockReader *r) {
    size_t cap = 4096, len = 0;
    int overflow = 0;
    r->too_long = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    for (;;) {
        if (r->pos >= r->len) {
            if (r->eof) break;
#ifdef _WIN32
            int n = recv(r->sock, r->buf, (int)sizeof r->buf, 0);
#else
            ssize_t n = recv(r->sock, r->buf, sizeof r->buf, 0);
#endif
            if (n <= 0) {
                if (n < 0 && recv_was_timeout()) r->timed_out = 1;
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
                r->too_long = overflow;
                return out;
            }
            if (len >= TETHER_LINE_MAX) {
                overflow = 1;
                continue; /* consume to the newline, keep nothing more */
            }
            if (len + 2 > cap) {
                cap *= 2;
                char *next = (char *)realloc(out, cap);
                if (!next) {
                    free(out);
                    return NULL;
                }
                out = next;
            }
            out[len++] = c;
        }
    }
    if (len == 0 && !overflow) {
        free(out);
        return NULL;
    }
    if (len && out[len - 1] == '\r') len--;
    out[len] = '\0';
    r->too_long = overflow;
    return out;
}

/* ---------- auth handshake ---------- */

/* Constant-time comparison: the work done does not depend on
 * where (or whether) the strings differ. */
static int token_equal(const char *attempt, const char *expected) {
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

/* Serialize a JSON-RPC id back out (mirrors dispatch.c). */
static void sb_put_id(StrBuf *sb, const Json *id) {
    if (!id || id->type == JSON_NULL) {
        sb_puts(sb, "null");
    } else if (id->type == JSON_STRING) {
        sb_put_json_string(sb, id->string);
    } else if (id->type == JSON_NUMBER) {
        double d = id->number;
        if (d >= -9007199254740992.0 && d <= 9007199254740992.0 &&
            d == (double)(long long)d)
            sb_printf(sb, "%lld", (long long)d);
        else
            sb_printf(sb, "%.17g", d);
    } else {
        sb_puts(sb, "null");
    }
}

static void send_error_line(SockFd s, const Json *id, int code,
                            const char *message) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_put_id(&sb, id);
    sb_printf(&sb, ",\"error\":{\"code\":%d,\"message\":", code);
    sb_put_json_string(&sb, message);
    sb_puts(&sb, "}}");
    if (sb.buf) send_all(s, sb.buf, sb.len);
    send_all(s, "\n", 1);
    sb_free(&sb);
}

static void send_auth_ok(SockFd s, const Json *id) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_put_id(&sb, id);
    sb_puts(&sb, ",\"result\":{\"authenticated\":true}}");
    if (sb.buf) send_all(s, sb.buf, sb.len);
    send_all(s, "\n", 1);
    sb_free(&sb);
}

/* The first line's tether/auth form: params.token must match
 * the configured pairing token (constant time) or a credential
 * minted by an earlier short-code pairing (its SHA-256 is in
 * paired-clients.txt). *via_paired is set to 1 for the second
 * path so the caller can journal which path authenticated.
 * Returns 1 when authenticated. On any failure an error reply
 * has been sent; the caller drops the connection. Neither the
 * configured token nor the attempted value is ever journaled. */
static int authenticate(TetherConfig *cfg, SockFd s, const Json *req,
                        int *via_paired) {
    *via_paired = 0;
    if (!req) {
        send_error_line(s, NULL, -32001, "authentication failed");
        return 0;
    }
    const Json *id = json_get(req, "id");
    const char *method = json_get_string(req, "method", NULL);
    const Json *params = json_get(req, "params");
    const char *token = json_get_string(params, "token", NULL);
    int ok = 0;
    if (method && strcmp(method, "tether/auth") == 0 && token) {
        if (token_equal(token, cfg->pairing_token)) {
            ok = 1;
        } else if (tether_pairing_credential_accepted(cfg, token)) {
            ok = 1;
            *via_paired = 1;
        }
    }
    if (ok) {
        send_auth_ok(s, id);
    } else {
        send_error_line(s, id, -32001, "authentication failed");
    }
    return ok;
}

/* The first line's tether/pair form: the short-code flow
 * (pairing.h). The code is sent to the client as a
 * tether/pair/code notification so the client can show it;
 * the response to the request itself is held until the owner
 * decides in the app, the request expires, or the client goes
 * away. While the decision is outstanding nothing is
 * dispatched: a line arriving in that window, or the client's
 * disconnect, ends the pairing (fail closed), as does the
 * kill switch. On approval the minted credential is the
 * response's payload and the connection proceeds to dispatch,
 * authenticated. Returns 1 only on that outcome. */
static int run_pairing(TetherConfig *cfg, SockFd s, const Json *req,
                       const char *peer) {
    const Json *id = json_get(req, "id");
    const Json *params = json_get(req, "params");
    const char *client_label = json_get_string(params, "client", NULL);

    if (tether_kill_switch_engaged(cfg)) {
        send_error_line(s, id, -32001, "pairing unavailable");
        return 0;
    }
    char code[TETHER_PAIR_CODE_LEN + 1];
    int ttl = 0;
    if (!tether_pairing_begin(cfg, peer, client_label,
                              code, sizeof code, &ttl)) {
        send_error_line(s, id, -32001, "pairing unavailable");
        return 0;
    }
    {
        StrBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"method\":"
                     "\"tether/pair/code\",\"params\":{\"code\":");
        sb_put_json_string(&sb, code);
        sb_printf(&sb, ",\"expires_in\":%d}}", ttl);
        if (sb.buf) send_all(s, sb.buf, sb.len);
        send_all(s, "\n", 1);
        sb_free(&sb);
    }

    for (;;) {
        if (!g_running) {
            tether_pairing_cancel(cfg, "listener stopped");
            return 0;
        }
        TetherPairOutcome outcome = tether_pairing_poll(cfg);
        if (outcome == TETHER_PAIR_APPROVED) {
            char credential[33];
            if (!tether_pairing_mint_credential(cfg, peer,
                                                credential,
                                                sizeof credential)) {
                send_error_line(s, id, -32001, "pairing failed");
                return 0;
            }
            StrBuf sb;
            sb_init(&sb);
            sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
            sb_put_id(&sb, id);
            sb_puts(&sb, ",\"result\":{\"paired\":true,"
                         "\"credential\":");
            sb_put_json_string(&sb, credential);
            sb_puts(&sb, ",\"path\":\"short-code\"}}");
            if (sb.buf) send_all(s, sb.buf, sb.len);
            send_all(s, "\n", 1);
            sb_free(&sb);
            {
                char note[128];
                snprintf(note, sizeof note,
                         "short-code path; credential delivered "
                         "to %s", peer);
                tether_journal(cfg, "listener", "pair approved",
                               note);
            }
            return 1;
        }
        if (outcome == TETHER_PAIR_DENIED) {
            send_error_line(s, id, -32002,
                            "pairing denied in the app");
            return 0;
        }
        if (outcome == TETHER_PAIR_EXPIRED) {
            send_error_line(s, id, -32003,
                            "pairing request expired");
            return 0;
        }
        if (outcome == TETHER_PAIR_LOCKED_OUT) {
            send_error_line(s, id, -32004,
                            "too many mismatched codes; pairing "
                            "ended");
            return 0;
        }
        if (tether_kill_switch_engaged(cfg)) {
            tether_pairing_cancel(cfg, "kill switch engaged");
            send_error_line(s, id, -32001, "pairing cancelled");
            return 0;
        }
        /* Wait a beat for the decision, watching the socket:
         * a client that speaks out of turn or hangs up ends
         * the pairing. */
        fd_set rfds;
        FD_ZERO(&rfds);
#ifdef _WIN32
        FD_SET((SOCKET)s, &rfds);
#else
        FD_SET(s, &rfds);
#endif
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200 * 1000;
        int ready = select((int)(s + 1), &rfds, NULL, NULL, &tv);
        if (ready > 0) {
            char peek;
#ifdef _WIN32
            int n = recv(s, &peek, 1, MSG_PEEK);
#else
            ssize_t n = recv(s, &peek, 1, MSG_PEEK);
#endif
            if (n <= 0) {
                tether_pairing_cancel(cfg, "client disconnected");
                return 0;
            }
            tether_pairing_cancel(cfg,
                                  "client sent data while pairing "
                                  "was pending");
            send_error_line(s, id, -32001,
                            "unexpected message during pairing");
            return 0;
        }
    }
}

/* ---------- connection + accept loop ---------- */

static void serve_client(TetherConfig *cfg, SockFd client, const char *peer) {
    tether_journal(cfg, "listener", "connect", peer);
    set_peer(peer);
    set_authed(0);
    /* Bound the session from its first byte (see the
     * session-bounds block): keepalive and the send bound now,
     * the auth receive bound until auth succeeds. */
    session_socket_arm(client);
    set_sock_timeout(client, SO_RCVTIMEO, SESSION_AUTH_TIMEOUT_MS);
    const int idle_ms = session_idle_timeout_ms();
    long long last_activity = listener_now_ms();
    int authed = 0;
    SockReader reader;
    memset(&reader, 0, sizeof reader);
    reader.sock = client;

    char *first = reader_line(&reader);
    if (first) {
        if (reader.too_long) {
            /* An overlong first line is answered and dropped
             * without ever reaching authentication (Finding 2). */
            send_error_line(client, NULL, -32600,
                            "request line exceeds the 1 MiB limit; "
                            "the line was discarded");
            tether_journal(cfg, "listener", "line too long",
                           "connection dropped");
        } else {
            char err[128];
            Json *req = json_parse(first, err, sizeof err);
            const char *method =
                req ? json_get_string(req, "method", NULL) : NULL;
            int via_pair = 0;
            int via_paired = 0;
            if (method && strcmp(method, "tether/pair") == 0) {
                via_pair = 1;
                authed = run_pairing(cfg, client, req, peer);
            } else {
                authed = authenticate(cfg, client, req, &via_paired);
            }
            if (authed) {
                /* Authenticated: the status may now say so, and
                 * the receive bound widens from the auth bound
                 * to the session idle bound. Any line, a ping
                 * included, counts as activity. */
                set_authed(1);
                set_sock_timeout(client, SO_RCVTIMEO, idle_ms);
                last_activity = listener_now_ms();
                if (via_pair) {
                    tether_journal(cfg, "listener", "auth ok",
                                   "short-code pairing");
                } else if (via_paired) {
                    tether_journal(cfg, "listener", "auth ok",
                                   "paired credential");
                } else {
                    tether_journal(cfg, "listener", "auth ok", peer);
                }
                char *line;
                int done = 0;
                while (!done && (line = reader_line(&reader)) != NULL) {
                    last_activity = listener_now_ms();
                    if (reader.too_long) {
                        send_error_line(client, NULL, -32600,
                                        "request line exceeds the 1 MiB "
                                        "limit; the line was discarded");
                        tether_journal(cfg, "listener", "line too long",
                                       "line discarded, still serving");
                    } else if (line[0] != '\0') {
                        done = tether_dispatch_line(cfg, "tailnet", line,
                                                    emit_socket, &client);
                    }
                    free(line);
                }
            } else if (!via_pair) {
                /* The pairing flow journals its own outcomes. */
                tether_journal(cfg, "listener", "auth failed",
                               "connection dropped");
            }
            json_free(req);
        }
        free(first);
    }
    if (reader.timed_out) {
        /* The bound, not the peer, ended this session: say so,
         * with the phase and the silence that tripped it. This
         * line is the wedge fix working, and it is deliberately
         * rare (a reap is an event, not a heartbeat). */
        char note[192];
        long long silent_s =
            (listener_now_ms() - last_activity) / 1000;
        snprintf(note, sizeof note,
                 "%s; %s bound tripped after %lld s of silence; "
                 "slot freed",
                 peer,
                 authed ? "session idle" : "auth",
                 silent_s);
        tether_journal(cfg, "listener", "session reaped", note);
    }
    set_peer(NULL);
    set_authed(0);
    tether_journal(cfg, "listener", "disconnect", peer);
}

static void listener_loop(void) {
    TetherConfig *cfg = g_cfg;
    while (g_running) {
        /* Kill switch: while tether.stop exists, do not serve new
         * connections (dispatch also closes live ones per line). */
        if (tether_kill_switch_engaged(cfg)) {
            sleep_ms(100);
            continue;
        }
        /* Poll the listen socket so stop and the kill switch stay
         * responsive without a connection arriving. */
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
        int ready = select((int)(g_listen_sock + 1), &rfds, NULL, NULL, &tv);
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
        LOCK_EX();
        g_active_client = client;
        if (!g_running) {
#ifdef _WIN32
            shutdown(client, SD_BOTH);
#else
            shutdown(client, SHUT_RDWR);
#endif
        }
        UNLOCK_EX();
        serve_client(cfg, client, peer);
        LOCK_EX();
        g_active_client = INVALID_SOCK;
        close_sock(client);
        UNLOCK_EX();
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

/* ---------- public API (listener.h) ---------- */

int tether_listener_start(TetherConfig *cfg) {
    if (!cfg) return 0;
    if (!cfg->listen_enabled) return 0; /* off is the normal state */
    if (cfg->pairing_token[0] == '\0') {
        tether_journal(cfg, "listener", "start refused",
                       "listen=on but no pairing_token configured");
        return 0;
    }
    if (cfg->listen_port <= 0 || cfg->listen_port >= 65536) {
        tether_journal(cfg, "listener", "start refused",
                       "listen_port out of range");
        return 0;
    }
    /* A pairing never survives a restart (its connection is
     * gone); clear any stale request/decision files. */
    tether_pairing_init(cfg);

    /* Bind address: the env test hook wins; otherwise the
     * machine's Tailscale address. The result is checked, never
     * assumed: anything that is not a tailnet address (env hook
     * excepted) and 0.0.0.0 in every case is refused here. */
    unsigned long bind_ip = 0;
    const char *env_addr = getenv("MUSE_TETHER_LISTEN_ADDR");
    if (env_addr && *env_addr) {
        if (!parse_ipv4(env_addr, &bind_ip) || bind_ip == 0) {
            tether_journal(cfg, "listener", "start refused",
                           "MUSE_TETHER_LISTEN_ADDR is not a usable "
                           "IPv4 address");
            return 0;
        }
        char note[128];
        char addr_text[64];
        format_ipv4(bind_ip, addr_text, sizeof addr_text);
        snprintf(note, sizeof note,
                 "MUSE_TETHER_LISTEN_ADDR override in use: %s",
                 addr_text);
        tether_journal(cfg, "listener", "bind override", note);
    } else {
#ifdef _WIN32
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            tether_journal(cfg, "listener", "start refused",
                           "WSAStartup failed");
            return 0;
        }
        g_wsa_started = 1;
#endif
        if (!find_tailnet_addr(&bind_ip)) {
#ifdef _WIN32
            if (g_wsa_started) {
                WSACleanup();
                g_wsa_started = 0;
            }
#endif
            tether_journal(cfg, "listener", "start refused",
                           "no Tailscale address (100.64.0.0/10) on "
                           "any interface");
            return 0;
        }
        if (!ipv4_is_tailnet(bind_ip) || bind_ip == 0) {
            tether_journal(cfg, "listener", "start refused",
                           "selected bind address is not a Tailscale "
                           "address");
            return 0;
        }
    }

#ifdef _WIN32
    if (!g_wsa_started) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            tether_journal(cfg, "listener", "start refused",
                           "WSAStartup failed");
            return 0;
        }
        g_wsa_started = 1;
    }
#endif

    SockFd s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCK) {
        tether_journal(cfg, "listener", "start refused",
                       "socket creation failed");
        goto fail;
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
        addr.sin_port = htons((unsigned short)cfg->listen_port);
        if (bind(s, (struct sockaddr *)&addr, (socklen_t)sizeof addr) != 0) {
            tether_journal(cfg, "listener", "start refused",
                           "bind failed");
            close_sock(s);
            goto fail;
        }
    }
    if (listen(s, 8) != 0) {
        tether_journal(cfg, "listener", "start refused",
                       "listen failed");
        close_sock(s);
        goto fail;
    }

    g_cfg = cfg;
    g_listen_sock = s;
    g_port = cfg->listen_port;
    format_ipv4(bind_ip, g_bind_addr, sizeof g_bind_addr);
    g_peer[0] = '\0';
    g_running = 1;

#ifdef _WIN32
    g_thread = CreateThread(NULL, 0, listener_thread, NULL, 0, NULL);
    if (!g_thread) {
        g_running = 0;
        g_listen_sock = INVALID_SOCK;
        close_sock(s);
        tether_journal(cfg, "listener", "start refused",
                       "listener thread creation failed");
        goto fail;
    }
#else
    if (pthread_create(&g_thread, NULL, listener_thread, NULL) != 0) {
        g_running = 0;
        g_listen_sock = INVALID_SOCK;
        close_sock(s);
        tether_journal(cfg, "listener", "start refused",
                       "listener thread creation failed");
        goto fail;
    }
    g_thread_started = 1;
#endif

    {
        char note[128];
        snprintf(note, sizeof note, "%s:%d", g_bind_addr, g_port);
        tether_journal(cfg, "listener", "listening", note);
    }
    return 1;

fail:
#ifdef _WIN32
    if (g_wsa_started) {
        WSACleanup();
        g_wsa_started = 0;
    }
#endif
    return 0;
}

void tether_listener_stop(void) {
    if (!g_running && g_listen_sock == INVALID_SOCK) return;
    LOCK_EX();
    g_running = 0;
    /* Wake a client that is waiting for input so shutdown does not
     * wait for its idle deadline. The listener thread closes it. */
    if (g_active_client != INVALID_SOCK) {
#ifdef _WIN32
        shutdown(g_active_client, SD_BOTH);
#else
        shutdown(g_active_client, SHUT_RDWR);
#endif
    }
    UNLOCK_EX();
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
    set_peer(NULL);
}

void tether_listener_status(char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    if (!g_running) {
        snprintf(out, out_len, "off");
        return;
    }
    LOCK_SH();
    if (g_peer[0] && g_authed)
        /* "Fully connected" means authenticated and serving:
         * the peer is registered at connect, before auth, so
         * the pre-auth state must not borrow this wording (the
         * 2026-12-29 wedges all sat behind a status that would
         * have read "connected" for a parked session). The
         * session bounds above are what make the claim honest:
         * an authenticated session is either active or inside
         * its idle bound, after which it is reaped and this
         * state clears. */
        snprintf(out, out_len, "fully connected %s", g_peer);
    else if (g_peer[0])
        snprintf(out, out_len, "connected %s (awaiting auth)", g_peer);
    else
        snprintf(out, out_len, "listening %s:%d", g_bind_addr, g_port);
    UNLOCK_SH();
}
