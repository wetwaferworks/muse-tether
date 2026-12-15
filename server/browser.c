/* browser.c - see browser.h and
 * docs/integration-phase4-browser.md (the design section is
 * normative for what is and is not claimed here).
 *
 * Gate subjects (grants.txt patterns match these, exact or with
 * a trailing '*' prefix, per server/core.c):
 *   browser_status                    "browser_status"
 *   browser_open                      "browser_open <url>"
 *   browser_inspect                   "browser_inspect"
 *   browser_act navigate              "browser_act_navigate <url>"
 *   browser_act click                 "browser_act_click <selector>"
 *   browser_act type                  "browser_act_type <selector> (<n> bytes)"
 *   browser_takeover takeover         "browser_takeover"
 *   browser_takeover resume           "browser_resume"
 * Typed text never appears in a subject, a summary, or a result:
 * only its byte count (the clipboard_write discipline).
 *
 * Order of operations for every tool: build the subject, check
 * the gate, check takeover, then act (systools.c's shape).
 *
 * Actuation is the Chrome DevTools Protocol (CDP) over a
 * hand-rolled WebSocket client (RFC 6455), implemented below
 * from the public protocol: HTTP /json/version discovery, the
 * WS upgrade handshake (SHA-1 + base64, FIPS 180-1 / RFC 4648),
 * masked client frames, Target attach in flatten mode, then
 * Page / Runtime / Input / Browser domain calls. The endpoint
 * is a Chromium-family browser on this machine: either one the
 * Tether launched (browser_open passes --remote-debugging-port
 * and the profile's --user-data-dir) or one the owner started
 * with --remote-debugging-port themselves. Default endpoint
 * 127.0.0.1:9222; MUSE_TETHER_CDP_ADDR ("host:port") and
 * MUSE_TETHER_CDP_PORT override it (the listener.c test-hook
 * idiom). Nothing here fabricates a page, a title, or a result:
 * when no endpoint answers, the tools say so plainly. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "browser.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET BSock;
#define BSOCK_INVALID INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int BSock;
#define BSOCK_INVALID (-1)
#endif

/* ---------------- Tether-side page state ----------------
 * What the Tether itself knows: the page it drives, under which
 * profile, and whether the user has taken control. Page content
 * is read live over CDP by browser_inspect; it is never cached
 * here. */
static int g_open;
static char g_url[TETHER_PATH_MAX];
static char g_profile[TETHER_PROFILE_NAME_MAX];
static int g_takeover;

/* ---------------- pure helpers ---------------- */

int tether_browser_profile_name_valid(const char *name) {
    if (!name || !*name) return 0;
    size_t n = strlen(name);
    if (n >= TETHER_PROFILE_NAME_MAX) return 0;
    if (name[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return 0;
        if (c == '.' && i + 1 < n && name[i + 1] == '.') return 0;
    }
    return 1;
}

const TetherBrowserProfile *tether_browser_find_profile(
    const TetherConfig *cfg, const char *name) {
    if (!cfg || !tether_browser_profile_name_valid(name)) return NULL;
    for (int i = 0; i < cfg->browser_profile_count; i++)
        if (strcmp(cfg->browser_profiles[i].name, name) == 0 &&
            cfg->browser_profiles[i].user_data_dir[0])
            return &cfg->browser_profiles[i];
    return NULL;
}

int tether_browser_profiles_share_dir(const TetherConfig *cfg) {
    if (!cfg) return 0;
    for (int i = 0; i < cfg->browser_profile_count; i++)
        for (int j = i + 1; j < cfg->browser_profile_count; j++)
            if (cfg->browser_profiles[i].user_data_dir[0] &&
                strcmp(cfg->browser_profiles[i].user_data_dir,
                       cfg->browser_profiles[j].user_data_dir) == 0)
                return 1;
    return 0;
}

int tether_browser_url_valid(const char *url) {
    if (!url) return 0;
    size_t host_at;
    if (strncmp(url, "http://", 7) == 0) host_at = 7;
    else if (strncmp(url, "https://", 8) == 0) host_at = 8;
    else return 0;
    if (!url[host_at] || url[host_at] == '/' || url[host_at] == '?')
        return 0;
    for (const char *p = url; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= ' ' || c == '"' || c == '\'' || c == '`') return 0;
    }
    return 1;
}

/* ---------------- SHA-1 (FIPS 180-1) + base64 (RFC 4648) ----------------
 * The WebSocket upgrade handshake needs exactly one digest:
 * Sec-WebSocket-Accept = base64(SHA-1(key + RFC 6455 GUID)).
 * Both are small, public, and written here from their specs;
 * the project grows no crypto dependency for them. */

typedef struct {
    uint32_t h[5];
    uint64_t total;
    unsigned char block[64];
    size_t used;
} Sha1Ctx;

static uint32_t sha1_rol(uint32_t v, int bits) {
    return (v << bits) | (v >> (32 - bits));
}

static void sha1_block(Sha1Ctx *c, const unsigned char *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 80; i++)
        w[i] = sha1_rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & cc) | (~b & d);           k = 0x5A827999u; }
        else if (i < 40) { f = b ^ cc ^ d;                    k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDCu; }
        else             { f = b ^ cc ^ d;                    k = 0xCA62C1D6u; }
        uint32_t tmp = sha1_rol(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = sha1_rol(b, 30); b = a; a = tmp;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(Sha1Ctx *c) {
    c->h[0] = 0x67452301u; c->h[1] = 0xEFCDAB89u; c->h[2] = 0x98BADCFEu;
    c->h[3] = 0x10325476u; c->h[4] = 0xC3D2E1F0u;
    c->total = 0;
    c->used = 0;
}

static void sha1_update(Sha1Ctx *c, const unsigned char *data, size_t len) {
    c->total += len;
    while (len > 0) {
        size_t n = 64 - c->used;
        if (n > len) n = len;
        memcpy(c->block + c->used, data, n);
        c->used += n;
        data += n;
        len -= n;
        if (c->used == 64) {
            sha1_block(c, c->block);
            c->used = 0;
        }
    }
}

static void sha1_final(Sha1Ctx *c, unsigned char digest[20]) {
    uint64_t bits = c->total * 8;
    unsigned char pad = 0x80;
    sha1_update(c, &pad, 1);
    pad = 0;
    while (c->used != 56) sha1_update(c, &pad, 1);
    unsigned char lenbuf[8];
    for (int i = 0; i < 8; i++)
        lenbuf[i] = (unsigned char)(bits >> (56 - i * 8));
    /* Feed the length through the block machinery by hand:
     * sha1_update would count it in total, which no longer
     * matters, but used must be exactly 56 here. */
    memcpy(c->block + c->used, lenbuf, 8);
    sha1_block(c, c->block);
    for (int i = 0; i < 5; i++) {
        digest[i * 4] = (unsigned char)(c->h[i] >> 24);
        digest[i * 4 + 1] = (unsigned char)(c->h[i] >> 16);
        digest[i * 4 + 2] = (unsigned char)(c->h[i] >> 8);
        digest[i * 4 + 3] = (unsigned char)(c->h[i]);
    }
}

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64_encode(const unsigned char *in, size_t len,
                       char *out, size_t out_len) {
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        int rem = (int)(len - i);
        if (rem > 1) v |= (uint32_t)in[i + 1] << 8;
        if (rem > 2) v |= in[i + 2];
        char enc[5];
        enc[0] = B64[(v >> 18) & 63];
        enc[1] = B64[(v >> 12) & 63];
        enc[2] = rem > 1 ? B64[(v >> 6) & 63] : '=';
        enc[3] = rem > 2 ? B64[v & 63] : '=';
        enc[4] = '\0';
        if (o + 4 >= out_len) break;
        memcpy(out + o, enc, 4);
        o += 4;
    }
    if (out_len) out[o] = '\0';
}

int tether_browser_ws_accept(const char *key_b64,
                             char *out, size_t out_len) {
    if (!key_b64 || !*key_b64 || out_len < 29) return 0;
    static const char GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    Sha1Ctx c;
    sha1_init(&c);
    sha1_update(&c, (const unsigned char *)key_b64, strlen(key_b64));
    sha1_update(&c, (const unsigned char *)GUID, strlen(GUID));
    unsigned char digest[20];
    sha1_final(&c, digest);
    b64_encode(digest, 20, out, out_len);
    return 1;
}

/* ---------------- CDP endpoint resolution ----------------
 * Default 127.0.0.1:9222 (the Chromium remote-debugging
 * default). MUSE_TETHER_CDP_ADDR ("host:port" or bare host)
 * and MUSE_TETHER_CDP_PORT override, in that order; the same
 * test-hook idiom as listener.c's MUSE_TETHER_LISTEN_ADDR. */

#define TETHER_CDP_DEFAULT_PORT 9222

void tether_browser_cdp_addr(char *host, size_t host_len, int *port) {
    snprintf(host, host_len, "127.0.0.1");
    *port = TETHER_CDP_DEFAULT_PORT;
    const char *env_port = getenv("MUSE_TETHER_CDP_PORT");
    if (env_port && *env_port) {
        int p = atoi(env_port);
        if (p > 0 && p < 65536) *port = p;
    }
    const char *env_addr = getenv("MUSE_TETHER_CDP_ADDR");
    if (env_addr && *env_addr) {
        const char *colon = strrchr(env_addr, ':');
        if (colon && colon != env_addr && colon[1]) {
            int p = atoi(colon + 1);
            size_t hl = (size_t)(colon - env_addr);
            if (p > 0 && p < 65536 && hl < host_len) {
                memcpy(host, env_addr, hl);
                host[hl] = '\0';
                *port = p;
                return;
            }
        }
        snprintf(host, host_len, "%s", env_addr);
    }
}

/* ---------------- gate + takeover ---------------- */

static int gate_or_explain(TetherConfig *cfg, const char *origin,
                           const char *subject, StrBuf *out) {
    if (tether_permission_check_from(cfg, origin, subject)) return 1;
    sb_printf(out,
              "Permission not granted. Muse Tether is in ask-first mode and no "
              "grant pattern in grants.txt matches this call's subject. The "
              "request has been recorded in permission-requests.log in the "
              "Muse Tether data directory. The machine's owner can allow it "
              "once from the app, or allow it forever by adding a matching "
              "pattern to grants.txt.\n"
              "Subject: %s", subject);
    return 0;
}

static int takeover_or_explain(const char *tool, StrBuf *out) {
    if (!g_takeover) return 1;
    sb_printf(out,
              "%s: the user has taken over browser control (U-11). Agent "
              "browser control is paused until the user resumes it with "
              "browser_takeover {\"action\":\"resume\"}. No browser action "
              "was taken.", tool);
    return 0;
}

#ifndef _WIN32
static int unavailable(StrBuf *out, const char *tool) {
    sb_printf(out,
              "%s: unavailable on this machine (no Windows desktop "
              "session, and no DevTools endpoint answered). This tool "
              "works against the workstation's browser on Windows; "
              "this machine has none, and no result was fabricated.",
              tool);
    return 1;
}
#endif

/* ---------------- CDP transport state ---------------- */

static BSock g_ws = BSOCK_INVALID;
static int g_cdp_up = 0;
static long g_cdp_next_id = 0;
static char g_cdp_session[160];
static char g_cdp_target[160];
static char g_cdp_host[128];
static int g_cdp_port = 0;
/* Unparsed bytes already read from the socket (frame bytes can
 * share a recv with the handshake tail or the next frame). */
static unsigned char *g_rx = NULL;
static size_t g_rx_len = 0, g_rx_cap = 0;
/* Set when Page.loadEventFired is seen while pumping. */
static int g_load_fired = 0;

/* Set when the transport dies mid-read (peer closed or a hard
 * recv error), as opposed to a plain timeout: callers fail fast
 * instead of waiting out their deadline on a dead socket. */
static int g_ws_dead = 0;

/* F-13 download tracking: Browser.downloadWillBegin /
 * downloadProgress events, newest kept last. */
#define CDP_DL_MAX 16
typedef struct {
    char guid[64];
    char filename[256];
    char state[24]; /* inProgress | completed | canceled */
    double received;
    double total;
} CdpDownload;
static CdpDownload g_dls[CDP_DL_MAX];
static int g_dl_count = 0;

static long now_ms(void) {
#ifdef _WIN32
    return (long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
#endif
}

/* Small xorshift PRNG for WS mask keys and the handshake nonce:
 * uniqueness is all they need, never secrecy. */
static uint32_t g_rng = 0;
static uint32_t rng_next(void) {
    if (!g_rng) {
#ifdef _WIN32
        g_rng = (uint32_t)GetTickCount64() ^ (uint32_t)GetCurrentProcessId() ^
                0x9E3779B9u;
#else
        g_rng = (uint32_t)time(NULL) ^ ((uint32_t)getpid() << 16) ^ 0x9E3779B9u;
#endif
        if (!g_rng) g_rng = 0x2545F491u;
    }
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static void sock_close(BSock s) {
    if (s == BSOCK_INVALID) return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

/* Connect to host:port (a name or dotted quad) with a bounded
 * wait. Loopback refuses instantly; the deadline only matters
 * for a name that resolves somewhere slow. */
static BSock tcp_connect(const char *host, int port, int timeout_ms) {
#ifdef _WIN32
    static int wsa_done = 0;
    if (!wsa_done) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return BSOCK_INVALID;
        wsa_done = 1;
    }
#endif
    char port_str[16];
    snprintf(port_str, sizeof port_str, "%d", port);
    struct addrinfo hints, *res = NULL, *ai;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0) return BSOCK_INVALID;
    BSock s = BSOCK_INVALID;
    long deadline = now_ms() + timeout_ms;
    for (ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == BSOCK_INVALID) continue;
        /* Bounded blocking connect: non-blocking + select. */
#ifdef _WIN32
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
#else
        int flags = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
        int rc = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (rc != 0) {
            fd_set wf;
            FD_ZERO(&wf);
            FD_SET(s, &wf);
            long left = deadline - now_ms();
            if (left < 0) left = 0;
            struct timeval tv;
            tv.tv_sec = left / 1000;
            tv.tv_usec = (left % 1000) * 1000;
            if (select((int)(s + 1), NULL, &wf, NULL, &tv) <= 0) {
                sock_close(s);
                s = BSOCK_INVALID;
                continue;
            }
            int err = 0;
#ifdef _WIN32
            int elen = sizeof err;
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &elen);
#else
            socklen_t elen = sizeof err;
            getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &elen);
#endif
            if (err != 0) {
                sock_close(s);
                s = BSOCK_INVALID;
                continue;
            }
        }
#ifdef _WIN32
        nb = 0;
        ioctlsocket(s, FIONBIO, &nb);
#else
        fcntl(s, F_SETFL, flags);
#endif
        break;
    }
    freeaddrinfo(res);
    return s;
}

static int sock_send_all(BSock s, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
#ifdef _WIN32
        int n = send(s, data + off, (int)(len - off), 0);
#else
        ssize_t n = send(s, data + off, len - off, 0);
#endif
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

/* Append whatever the socket has (waiting up to timeout_ms) to
 * g_rx. Returns 1 when bytes arrived, 0 on timeout, -1 closed. */
static int rx_fill(int timeout_ms) {
    fd_set rf;
    FD_ZERO(&rf);
    FD_SET(g_ws, &rf);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int rc = select((int)(g_ws + 1), &rf, NULL, NULL, &tv);
    if (rc < 0) return -1;
    if (rc == 0) return 0;
    if (g_rx_cap - g_rx_len < 16384) {
        size_t ncap = g_rx_cap ? g_rx_cap * 2 : 32768;
        unsigned char *nb = realloc(g_rx, ncap);
        if (!nb) return -1;
        g_rx = nb;
        g_rx_cap = ncap;
    }
#ifdef _WIN32
    int n = recv(g_ws, (char *)g_rx + g_rx_len, (int)(g_rx_cap - g_rx_len), 0);
#else
    ssize_t n = recv(g_ws, g_rx + g_rx_len, g_rx_cap - g_rx_len, 0);
#endif
    if (n <= 0) return -1;
    g_rx_len += (size_t)n;
    return 1;
}

/* ---------------- WebSocket (RFC 6455, client) ---------------- */

static int ws_send_frame(unsigned char opcode,
                         const unsigned char *data, size_t len) {
    unsigned char hdr[14];
    size_t h = 0;
    hdr[h++] = (unsigned char)(0x80 | opcode);
    uint32_t m = rng_next();
    unsigned char mask[4] = {(unsigned char)(m >> 24), (unsigned char)(m >> 16),
                             (unsigned char)(m >> 8), (unsigned char)m};
    if (len < 126) {
        hdr[h++] = (unsigned char)(0x80 | len);
    } else if (len <= 0xFFFF) {
        hdr[h++] = (unsigned char)(0x80 | 126);
        hdr[h++] = (unsigned char)(len >> 8);
        hdr[h++] = (unsigned char)(len & 0xFF);
    } else {
        hdr[h++] = (unsigned char)(0x80 | 127);
        for (int i = 7; i >= 0; i--)
            hdr[h++] = (unsigned char)((len >> (i * 8)) & 0xFF);
    }
    memcpy(hdr + h, mask, 4);
    h += 4;
    if (sock_send_all(g_ws, (const char *)hdr, h) < 0) return -1;
    unsigned char chunk[4096];
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > sizeof chunk) n = sizeof chunk;
        for (size_t i = 0; i < n; i++)
            chunk[i] = (unsigned char)(data[off + i] ^ mask[(off + i) % 4]);
        if (sock_send_all(g_ws, (const char *)chunk, n) < 0) return -1;
        off += n;
    }
    return 0;
}

#define WS_MSG_MAX (8u * 1024u * 1024u)

/* Frame-parser state. It persists across ws_recv_message calls
 * on purpose: a read that times out mid-frame must lose nothing,
 * because the next call resumes exactly where this one stopped.
 * (The first version of this layer consumed header and payload
 * bytes into locals and dropped them on timeout, which
 * desynchronized the stream and silently ate event messages
 * that arrived between tool calls, downloads among them.) */
static struct {
    unsigned char hdr[14];
    size_t hdr_have, hdr_need;
    int in_payload;
    int fin, opcode, masked;
    unsigned char mask[4];
    uint64_t pay_left, pay_pos;
    unsigned char ctl[125];
    size_t ctl_len;
} g_fr;
static unsigned char *g_asm = NULL;
static size_t g_asm_len = 0, g_asm_cap = 0;

static void fr_reset(void) {
    memset(&g_fr, 0, sizeof g_fr);
    g_asm_len = 0;
}

/* Move up to n bytes from g_rx into dst, filling from the
 * socket while the deadline lasts. Returns the count moved
 * (short only at the deadline or on a dead transport). */
static size_t rx_move(unsigned char *dst, size_t n, long deadline) {
    size_t got = 0;
    while (got < n) {
        if (g_rx_len > 0) {
            size_t take = g_rx_len < n - got ? g_rx_len : n - got;
            memcpy(dst + got, g_rx, take);
            memmove(g_rx, g_rx + take, g_rx_len - take);
            g_rx_len -= take;
            got += take;
            continue;
        }
        long left = deadline - now_ms();
        if (left <= 0) break;
        if (rx_fill((int)left) < 0) {
            g_ws_dead = 1;
            break;
        }
    }
    return got;
}

/* Read one complete message (fragmentation reassembled, pings
 * answered). Malloc'd, caller frees. NULL on timeout or close;
 * on timeout every byte of parser state is kept for the next
 * call, so a message that straddles two calls is still whole. */
static char *ws_recv_message(int timeout_ms) {
    long deadline = now_ms() + timeout_ms;
    for (;;) {
        if (g_ws_dead) return NULL;
        if (!g_fr.in_payload) {
            /* Accumulate the header: 2 fixed bytes, then the
             * extended length and mask it announces. */
            if (g_fr.hdr_have < 2) {
                g_fr.hdr_have += rx_move(g_fr.hdr + g_fr.hdr_have,
                                         2 - g_fr.hdr_have, deadline);
                if (g_fr.hdr_have < 2) return NULL;
                size_t need = 2;
                uint64_t len = g_fr.hdr[1] & 0x7F;
                if (len == 126) need += 2;
                else if (len == 127) need += 8;
                if (g_fr.hdr[1] & 0x80) need += 4;
                g_fr.hdr_need = need;
            }
            if (g_fr.hdr_have < g_fr.hdr_need) {
                g_fr.hdr_have += rx_move(g_fr.hdr + g_fr.hdr_have,
                                         g_fr.hdr_need - g_fr.hdr_have,
                                         deadline);
                if (g_fr.hdr_have < g_fr.hdr_need) return NULL;
            }
            g_fr.fin = (g_fr.hdr[0] & 0x80) != 0;
            g_fr.opcode = g_fr.hdr[0] & 0x0F;
            g_fr.masked = (g_fr.hdr[1] & 0x80) != 0;
            uint64_t len = g_fr.hdr[1] & 0x7F;
            size_t off = 2;
            if (len == 126) {
                len = ((uint64_t)g_fr.hdr[2] << 8) | g_fr.hdr[3];
                off = 4;
            } else if (len == 127) {
                len = 0;
                for (int i = 0; i < 8; i++)
                    len = (len << 8) | g_fr.hdr[2 + i];
                off = 10;
            }
            if (g_fr.masked) {
                memcpy(g_fr.mask, g_fr.hdr + off, 4);
            } else {
                memset(g_fr.mask, 0, 4);
            }
            if (len > WS_MSG_MAX && g_fr.opcode != 0x9 &&
                g_fr.opcode != 0xA && g_fr.opcode != 0x8) {
                /* An absurd frame: the stream is lost, so say
                 * so. Without the dead flag, every later call
                 * re-parsed this same header and failed again
                 * instantly, the caller spun until its deadline,
                 * and the session was never closed. */
                g_ws_dead = 1;
                return NULL;
            }
            g_fr.pay_left = len;
            g_fr.pay_pos = 0;
            g_fr.ctl_len = 0;
            g_fr.in_payload = 1;
        }
        /* Payload: stream it into the assembly buffer (or the
         * small control buffer), unmasking on the way. */
        while (g_fr.pay_left > 0) {
            int is_ctl = g_fr.opcode == 0x9 || g_fr.opcode == 0xA ||
                         g_fr.opcode == 0x8;
            unsigned char scratch[4096];
            size_t want = g_fr.pay_left > sizeof scratch
                              ? sizeof scratch
                              : (size_t)g_fr.pay_left;
            size_t got = rx_move(scratch, want, deadline);
            if (got == 0) return NULL; /* deadline, state kept */
            for (size_t i = 0; i < got; i++)
                if (g_fr.masked)
                    scratch[i] = (unsigned char)(
                        scratch[i] ^ g_fr.mask[(g_fr.pay_pos + i) % 4]);
            if (is_ctl) {
                size_t room = sizeof g_fr.ctl - g_fr.ctl_len;
                size_t keep = got < room ? got : room;
                memcpy(g_fr.ctl + g_fr.ctl_len, scratch, keep);
                g_fr.ctl_len += keep;
            } else {
                if (g_asm_len + got > WS_MSG_MAX) {
                    /* The per-frame cap does not bound a
                     * message: a peer can send continuation
                     * frames forever and grow this buffer without
                     * limit. A message past the cap loses the
                     * stream, like an absurd single frame. */
                    g_ws_dead = 1;
                    return NULL;
                }
                if (g_asm_len + got + 1 > g_asm_cap) {
                    size_t ncap = (g_asm_len + got + 1) * 2;
                    unsigned char *nb = realloc(g_asm, ncap);
                    if (!nb) return NULL;
                    g_asm = nb;
                    g_asm_cap = ncap;
                }
                memcpy(g_asm + g_asm_len, scratch, got);
                g_asm_len += got;
            }
            g_fr.pay_left -= got;
            g_fr.pay_pos += got;
        }
        int opcode = g_fr.opcode, fin = g_fr.fin;
        g_fr.in_payload = 0;
        g_fr.hdr_have = 0;
        g_fr.hdr_need = 0;
        if (opcode == 0x9) { /* ping -> pong */
            ws_send_frame(0xA, g_fr.ctl, g_fr.ctl_len);
            continue;
        }
        if (opcode == 0xA) continue; /* pong */
        if (opcode == 0x8) {         /* close */
            g_ws_dead = 1;
            return NULL;
        }
        if (fin) {
            if (g_asm_len + 1 > g_asm_cap) {
                unsigned char *nb = realloc(g_asm, g_asm_len + 1);
                if (!nb) return NULL;
                g_asm = nb;
                g_asm_cap = g_asm_len + 1;
            }
            g_asm[g_asm_len] = '\0';
            char *out = (char *)g_asm;
            g_asm = NULL;
            g_asm_len = 0;
            g_asm_cap = 0;
            return out;
        }
        /* Continuation frame pending: keep assembling, still
         * bounded by this call's deadline. */
        if (now_ms() >= deadline) return NULL;
    }
}

/* HTTP GET over a fresh connection; returns the malloc'd body
 * (headers stripped) or NULL. The CDP discovery endpoints
 * (/json/version) answer and close; 64 KiB is far beyond them. */
static char *http_get_body(const char *host, int port, const char *path) {
    BSock s = tcp_connect(host, port, 2000);
    if (s == BSOCK_INVALID) return NULL;
    char req[1024];
    snprintf(req, sizeof req,
             "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n",
             path, host, port);
    if (sock_send_all(s, req, strlen(req)) < 0) {
        sock_close(s);
        return NULL;
    }
    size_t cap = 65536, len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        sock_close(s);
        return NULL;
    }
    long deadline = now_ms() + 3000;
    for (;;) {
        if (len + 4096 > cap) break;
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(s, &rf);
        long left = deadline - now_ms();
        if (left <= 0) break;
        struct timeval tv;
        tv.tv_sec = left / 1000;
        tv.tv_usec = (left % 1000) * 1000;
        if (select((int)(s + 1), &rf, NULL, NULL, &tv) <= 0) break;
#ifdef _WIN32
        int n = recv(s, buf + len, (int)(cap - len - 1), 0);
#else
        ssize_t n = recv(s, buf + len, cap - len - 1, 0);
#endif
        if (n <= 0) break;
        len += (size_t)n;
    }
    sock_close(s);
    buf[len] = '\0';
    if (strncmp(buf, "HTTP/", 5) != 0 || !strstr(buf, " 200 ")) {
        free(buf);
        return NULL;
    }
    char *body = strstr(buf, "\r\n\r\n");
    if (!body) {
        free(buf);
        return NULL;
    }
    body += 4;
    char *out = strdup(body);
    free(buf);
    return out;
}

/* Case-insensitive prefix test (header names in the WS
 * handshake); local so no platform casing header is needed. */
static int ci_prefix(const char *s, const char *prefix) {
    while (*prefix) {
        char a = *s, b = *prefix;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
        s++;
        prefix++;
    }
    return 1;
}

/* The WebSocket upgrade. Keeps any frame bytes that arrived with
 * the handshake response in g_rx. */
static int ws_connect(const char *host, int port, const char *path) {
    g_ws = tcp_connect(host, port, 2000);
    if (g_ws == BSOCK_INVALID) return 0;
    g_rx_len = 0;
    g_ws_dead = 0;
    fr_reset();
    unsigned char nonce[16];
    for (int i = 0; i < 16; i += 4) {
        uint32_t r = rng_next();
        memcpy(nonce + i, &r, 4);
    }
    char key[40];
    b64_encode(nonce, 16, key, sizeof key);
    char expect[40];
    if (!tether_browser_ws_accept(key, expect, sizeof expect)) {
        sock_close(g_ws);
        g_ws = BSOCK_INVALID;
        return 0;
    }
    char req[1024];
    snprintf(req, sizeof req,
             "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\n"
             "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
             "Sec-WebSocket-Version: 13\r\n\r\n",
             path, host, port, key);
    if (sock_send_all(g_ws, req, strlen(req)) < 0) goto fail;
    /* Read to the end of the response headers. One byte of the
     * buffer is reserved for the NUL the scan writes: a peer
     * that sends a bufferful of header bytes with no terminator
     * (any non-CDP service on the port, or a hostile endpoint)
     * must fail the handshake. Filling every byte would write
     * the NUL one past the allocation, and with the take at 0
     * the loop would spin there forever, never reaching the
     * deadline check on the fill path. */
    {
        size_t cap = 16384, len = 0;
        char *buf = malloc(cap);
        if (!buf) goto fail;
        long deadline = now_ms() + 3000;
        char *end = NULL;
        while (!end) {
            if (g_rx_len > 0) {
                size_t room = (cap - 1) - len;
                size_t take = g_rx_len < room ? g_rx_len : room;
                memcpy(buf + len, g_rx, take);
                memmove(g_rx, g_rx + take, g_rx_len - take);
                g_rx_len -= take;
                len += take;
            } else {
                if (rx_fill((int)(deadline - now_ms())) <= 0) {
                    free(buf);
                    goto fail;
                }
                continue;
            }
            buf[len] = '\0';
            end = strstr(buf, "\r\n\r\n");
            if (!end && len >= cap - 1) {
                /* Headers that do not fit are a failed
                 * handshake, answered by closing it. */
                free(buf);
                goto fail;
            }
        }
        buf[len] = '\0';
        int ok = strstr(buf, " 101 ") != NULL;
        /* Sec-WebSocket-Accept check (header names are
         * case-insensitive; the value must match exactly). */
        if (ok) {
            const char *acc = NULL;
            for (const char *p = buf; *p; p++) {
                if ((p == buf || p[-1] == '\n') &&
                    ci_prefix(p, "Sec-WebSocket-Accept:")) {
                    acc = p + 21;
                    break;
                }
            }
            if (acc) {
                while (*acc == ' ') acc++;
                size_t vl = strcspn(acc, "\r\n");
                ok = vl == strlen(expect) && strncmp(acc, expect, vl) == 0;
            }
        }
        /* Bytes past the header end belong to the frame stream. */
        size_t hdr_len = (size_t)(end + 4 - buf);
        if (len > hdr_len) {
            size_t extra = len - hdr_len;
            if (g_rx_cap < extra) {
                unsigned char *nb = realloc(g_rx, extra);
                if (!nb) {
                    free(buf);
                    goto fail;
                }
                g_rx = nb;
                g_rx_cap = extra;
            }
            memcpy(g_rx, buf + hdr_len, extra);
            g_rx_len = extra;
        }
        free(buf);
        if (!ok) goto fail;
    }
    return 1;
fail:
    sock_close(g_ws);
    g_ws = BSOCK_INVALID;
    g_rx_len = 0;
    return 0;
}

static void cdp_close(void) {
    if (g_ws != BSOCK_INVALID) {
        sock_close(g_ws);
        g_ws = BSOCK_INVALID;
    }
    g_cdp_up = 0;
    g_cdp_session[0] = '\0';
    g_cdp_target[0] = '\0';
    g_rx_len = 0;
    g_ws_dead = 0;
    fr_reset();
}

/* ---------------- CDP message layer ---------------- */

static void dl_note_event(const Json *msg) {
    const char *method = json_get_string(msg, "method", NULL);
    if (!method) return;
    int will_begin = strcmp(method, "Browser.downloadWillBegin") == 0 ||
                     strcmp(method, "Page.downloadWillBegin") == 0;
    int progress = strcmp(method, "Browser.downloadProgress") == 0 ||
                   strcmp(method, "Page.downloadProgress") == 0;
    if (strcmp(method, "Page.loadEventFired") == 0) {
        g_load_fired = 1;
        return;
    }
    if (!will_begin && !progress) return;
    const Json *params = json_get(msg, "params");
    if (!params) return;
    const char *guid = json_get_string(params, "guid", "");
    CdpDownload *dl = NULL;
    for (int i = 0; i < g_dl_count; i++)
        if (strcmp(g_dls[i].guid, guid) == 0) dl = &g_dls[i];
    if (!dl) {
        if (g_dl_count >= CDP_DL_MAX) {
            memmove(&g_dls[0], &g_dls[1],
                    sizeof g_dls - sizeof g_dls[0]);
            g_dl_count = CDP_DL_MAX - 1;
        }
        dl = &g_dls[g_dl_count++];
        memset(dl, 0, sizeof *dl);
        snprintf(dl->guid, sizeof dl->guid, "%s", guid);
        snprintf(dl->state, sizeof dl->state, "inProgress");
    }
    if (will_begin) {
        const char *fn = json_get_string(params, "suggestedFilename", "");
        if (*fn) snprintf(dl->filename, sizeof dl->filename, "%s", fn);
    } else {
        const char *st = json_get_string(params, "state", NULL);
        /* The Page domain spells the terminal state "complete",
         * the Browser domain "completed"; status speaks one
         * vocabulary. */
        if (st && strcmp(st, "complete") == 0) st = "completed";
        if (st) snprintf(dl->state, sizeof dl->state, "%s", st);
        dl->received = json_get_number(params, "receivedBytes", dl->received);
        dl->total = json_get_number(params, "totalBytes", dl->total);
    }
}

/* Read and process one message. A response whose id is want_id
 * is returned in *resp (caller frees the Json root); events are
 * applied to state; other responses are dropped (see below).
 * Returns 1 when a message was processed, 0 otherwise. */
static int cdp_pump_once(long want_id, Json **resp, int timeout_ms) {
    *resp = NULL;
    char *text = ws_recv_message(timeout_ms);
    if (!text) return 0;
    char err[96];
    Json *msg = json_parse(text, err, sizeof err);
    free(text);
    if (!msg) return 1; /* unparseable: not ours to use, move on */
    const Json *idv = json_get(msg, "id");
    if (idv && idv->type == JSON_NUMBER) {
        if ((long)idv->number == want_id) {
            *resp = msg;
            return 1;
        }
        /* A response nobody is waiting for: this happens only
         * for a call answered during a load wait, and the only
         * calls in flight then are fire-and-forget enables
         * whose callers have already returned. Dropping it is
         * correct; nothing re-claims it. */
        json_free(msg);
        return 1;
    }
    dl_note_event(msg);
    json_free(msg);
    return 1;
}

/* Send one CDP call and wait for its response (10s bound).
 * On success *root_out owns the whole response (free with
 * json_free) and 1 is returned; the caller reads "result" or
 * "error" from it. Transport failure closes the session. */
static int cdp_call(const char *method, const char *params_json,
                    const char *session_id, Json **root_out) {
    *root_out = NULL;
    if (g_ws == BSOCK_INVALID) return 0;
    long id = ++g_cdp_next_id;
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"id\":%ld,\"method\":", id);
    sb_put_json_string(&sb, method);
    if (params_json) sb_printf(&sb, ",\"params\":%s", params_json);
    if (session_id && *session_id) {
        sb_puts(&sb, ",\"sessionId\":");
        sb_put_json_string(&sb, session_id);
    }
    sb_putc(&sb, '}');
    if (ws_send_frame(0x1, (const unsigned char *)sb.buf, sb.len) < 0) {
        sb_free(&sb);
        cdp_close();
        return 0;
    }
    sb_free(&sb);
    long deadline = now_ms() + 10000;
    while (now_ms() < deadline) {
        Json *resp = NULL;
        cdp_pump_once(id, &resp, (int)(deadline - now_ms()));
        if (resp) {
            *root_out = resp;
            return 1;
        }
        if (g_ws_dead) {
            cdp_close();
            return 0;
        }
    }
    return 0;
}

/* Extract a CDP call's "result" object, or write the protocol
 * error into err. Returns the result node (owned by root). */
static const Json *cdp_result(const Json *root, char *err, size_t err_len) {
    const Json *e = json_get(root, "error");
    if (e) {
        const char *m = json_get_string(e, "message", "protocol error");
        snprintf(err, err_len, "%s", m);
        return NULL;
    }
    const Json *r = json_get(root, "result");
    if (!r) {
        snprintf(err, err_len, "empty CDP result");
        return NULL;
    }
    return r;
}

/* Wait (bounded) for the page load event, pumping events. */
static void cdp_wait_load(int timeout_ms) {
    long deadline = now_ms() + timeout_ms;
    while (!g_load_fired && now_ms() < deadline) {
        Json *resp = NULL;
        cdp_pump_once(-1, &resp, (int)(deadline - now_ms()));
        if (resp) json_free(resp); /* a stray response; drop it */
        if (g_ws_dead) {
            cdp_close();
            return;
        }
    }
}

/* Drain queued events (download progress above all) so the
 * state the tools report is current. Each read polls the socket
 * briefly: a zero timeout would only see bytes already copied
 * into the userspace buffer and none that are still in the
 * socket, which is exactly where events wait between calls. */
static void cdp_pump_now(void) {
    if (!g_cdp_up) return;
    for (int i = 0; i < 32; i++) {
        Json *resp = NULL;
        int rc = cdp_pump_once(-1, &resp, 120);
        if (resp) json_free(resp);
        if (rc <= 0) break;
    }
}

/* Runtime.evaluate returning a string value. 1 on success. */
static int cdp_eval_str(const char *expr, char *out, size_t out_len,
                        char *err, size_t err_len) {
    StrBuf p;
    sb_init(&p);
    sb_puts(&p, "{\"expression\":");
    sb_put_json_string(&p, expr);
    sb_puts(&p, ",\"returnByValue\":true}");
    Json *root = NULL;
    int ok = cdp_call("Runtime.evaluate", p.buf, g_cdp_session, &root);
    sb_free(&p);
    if (!ok) {
        snprintf(err, err_len, "DevTools endpoint stopped answering");
        return 0;
    }
    const Json *res = cdp_result(root, err, err_len);
    if (!res) {
        json_free(root);
        return 0;
    }
    if (json_get(res, "exceptionDetails")) {
        snprintf(err, err_len, "the page rejected the evaluation");
        json_free(root);
        return 0;
    }
    const Json *r = json_get(res, "result");
    const char *v = r ? json_get_string(r, "value", NULL) : NULL;
    if (!v) {
        const char *desc = r ? json_get_string(r, "description", "") : "";
        snprintf(out, out_len, "%s", desc);
    } else {
        snprintf(out, out_len, "%s", v);
    }
    json_free(root);
    return 1;
}

/* Connect + attach if not already up. On failure err says why
 * in plain words and 0 is returned. */
static int cdp_ensure(TetherConfig *cfg, char *err, size_t err_len) {
    if (g_cdp_up) {
        cdp_pump_now();
        return 1;
    }
    char host[128];
    int port;
    tether_browser_cdp_addr(host, sizeof host, &port);
    snprintf(g_cdp_host, sizeof g_cdp_host, "%s", host);
    g_cdp_port = port;

    char *version = http_get_body(host, port, "/json/version");
    if (!version) {
        snprintf(err, err_len,
                 "no DevTools endpoint answered at %s:%d", host, port);
        return 0;
    }
    char jerr[96];
    Json *vj = json_parse(version, jerr, sizeof jerr);
    free(version);
    const char *wsurl = vj ? json_get_string(vj, "webSocketDebuggerUrl", NULL)
                           : NULL;
    if (!wsurl || strncmp(wsurl, "ws://", 5) != 0) {
        json_free(vj);
        snprintf(err, err_len,
                 "the endpoint at %s:%d is not a DevTools endpoint",
                 host, port);
        return 0;
    }
    /* Split ws://host:port/path */
    char wshost[128];
    int wsport = port;
    char wspath[512];
    {
        const char *p = wsurl + 5;
        const char *slash = strchr(p, '/');
        const char *colon = strchr(p, ':');
        size_t hl;
        if (colon && (!slash || colon < slash)) {
            hl = (size_t)(colon - p);
            wsport = atoi(colon + 1);
        } else {
            hl = slash ? (size_t)(slash - p) : strlen(p);
        }
        if (hl >= sizeof wshost) hl = sizeof wshost - 1;
        memcpy(wshost, p, hl);
        wshost[hl] = '\0';
        snprintf(wspath, sizeof wspath, "%s", slash ? slash : "/");
    }
    json_free(vj);
    if (!ws_connect(wshost, wsport, wspath)) {
        snprintf(err, err_len,
                 "the DevTools WebSocket at %s:%d refused the upgrade",
                 wshost, wsport);
        return 0;
    }
    g_cdp_up = 1; /* transport up; attach completes the session */

    /* Find a page target, or create one. */
    Json *root = NULL;
    if (!cdp_call("Target.getTargets", NULL, NULL, &root)) {
        snprintf(err, err_len, "the DevTools endpoint did not answer");
        cdp_close();
        return 0;
    }
    const Json *res = cdp_result(root, err, err_len);
    char target_id[160] = "";
    if (res) {
        const Json *infos = json_get(res, "targetInfos");
        if (infos && infos->type == JSON_ARRAY) {
            for (size_t i = 0; i < infos->count; i++) {
                const Json *t = infos->items[i];
                const char *type = json_get_string(t, "type", "");
                const char *tid = json_get_string(t, "targetId", "");
                if (strcmp(type, "page") == 0 && *tid) {
                    snprintf(target_id, sizeof target_id, "%s", tid);
                    break;
                }
            }
        }
    }
    json_free(root);
    if (!target_id[0]) {
        StrBuf p;
        sb_init(&p);
        sb_puts(&p, "{\"url\":\"about:blank\"}");
        root = NULL;
        if (!cdp_call("Target.createTarget", p.buf, NULL, &root)) {
            sb_free(&p);
            snprintf(err, err_len, "could not create a page target");
            cdp_close();
            return 0;
        }
        sb_free(&p);
        res = cdp_result(root, err, err_len);
        const char *tid = res ? json_get_string(res, "targetId", "") : "";
        snprintf(target_id, sizeof target_id, "%s", tid);
        json_free(root);
        if (!target_id[0]) {
            cdp_close();
            return 0;
        }
    }
    snprintf(g_cdp_target, sizeof g_cdp_target, "%s", target_id);

    /* Attach in flatten mode: session-scoped commands from here. */
    {
        StrBuf p;
        sb_init(&p);
        sb_puts(&p, "{\"targetId\":");
        sb_put_json_string(&p, target_id);
        sb_puts(&p, ",\"flatten\":true}");
        root = NULL;
        int ok = cdp_call("Target.attachToTarget", p.buf, NULL, &root);
        sb_free(&p);
        if (!ok) {
            snprintf(err, err_len, "could not attach to the page target");
            cdp_close();
            return 0;
        }
        res = cdp_result(root, err, err_len);
        const char *sid = res ? json_get_string(res, "sessionId", "") : "";
        snprintf(g_cdp_session, sizeof g_cdp_session, "%s", sid);
        json_free(root);
        if (!g_cdp_session[0]) {
            cdp_close();
            return 0;
        }
    }

    /* Enable the domains the tools use. Failures here are not
     * fatal to the session; the first real call reports them. */
    root = NULL;
    if (cdp_call("Page.enable", NULL, g_cdp_session, &root)) json_free(root);
    root = NULL;
    if (cdp_call("Runtime.enable", NULL, g_cdp_session, &root))
        json_free(root);

    /* F-13: downloads land in the configured root (when one is
     * configured) and their events are tracked either way. */
    {
        StrBuf p;
        sb_init(&p);
        sb_puts(&p, "{\"behavior\":\"allow\",\"eventsEnabled\":true");
        if (cfg && cfg->browser_downloads_root[0]) {
            sb_puts(&p, ",\"downloadPath\":");
            sb_put_json_string(&p, cfg->browser_downloads_root);
        }
        sb_putc(&p, '}');
        root = NULL;
        if (cdp_call("Browser.setDownloadBehavior", p.buf, NULL, &root))
            json_free(root);
        sb_free(&p);
    }
    return 1;
}

/* Navigate the attached page and wait (bounded) for its load.
 * Updates g_url to the page's final location. */
static int cdp_navigate(const char *url, char *err, size_t err_len) {
    StrBuf p;
    sb_init(&p);
    sb_puts(&p, "{\"url\":");
    sb_put_json_string(&p, url);
    sb_putc(&p, '}');
    g_load_fired = 0;
    Json *root = NULL;
    int ok = cdp_call("Page.navigate", p.buf, g_cdp_session, &root);
    sb_free(&p);
    if (!ok) {
        snprintf(err, err_len, "DevTools endpoint stopped answering");
        return 0;
    }
    const Json *res = cdp_result(root, err, err_len);
    if (!res) {
        json_free(root);
        return 0;
    }
    const char *net_err = json_get_string(res, "errorText", NULL);
    if (net_err && *net_err) {
        snprintf(err, err_len, "the browser could not load the page: %s",
                 net_err);
        json_free(root);
        return 0;
    }
    json_free(root);
    cdp_wait_load(6000);
    char href[TETHER_PATH_MAX];
    if (cdp_eval_str("location.href", href, sizeof href, err, err_len))
        snprintf(g_url, sizeof g_url, "%s", href);
    else
        snprintf(g_url, sizeof g_url, "%s", url);
    g_open = 1;
    return 1;
}

void tether_browser_reset_state(void) {
    cdp_close();
    g_open = 0;
    g_url[0] = '\0';
    g_profile[0] = '\0';
    g_takeover = 0;
    g_dl_count = 0;
}

int tether_browser_takeover_active(void) { return g_takeover; }
void tether_browser_set_takeover(int active) { g_takeover = active ? 1 : 0; }

/* ---------------- browser_status ---------------- */

static int tool_status(TetherConfig *cfg, const char *origin,
                       StrBuf *out, char *summary, size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "browser_status");
    if (!gate_or_explain(cfg, origin, "browser_status", out)) return 1;
    if (g_cdp_up) cdp_pump_now();
    sb_puts(out, g_open ? "browser: open\n" : "browser: closed\n");
    sb_printf(out, "url: %s\n", g_open ? g_url : "(none)");
    sb_printf(out, "profile: %s\n",
              g_open && g_profile[0] ? g_profile : "(default)");
    sb_printf(out, "takeover: %s\n", g_takeover ? "active" : "inactive");
    sb_printf(out, "downloads_root: %s\n",
              cfg->browser_downloads_root[0]
                  ? cfg->browser_downloads_root : "(not configured)");
    sb_printf(out, "downloads_root_is_file_root: %s\n",
              cfg->browser_downloads_is_root ? "yes" : "no");
    sb_printf(out, "browser_exe: %s\n",
              cfg->browser_exe[0] ? cfg->browser_exe : "(system default)");
    if (cfg->browser_profile_count == 0) {
        sb_puts(out, "profiles: (none configured)\n");
    } else {
        for (int i = 0; i < cfg->browser_profile_count; i++)
            sb_printf(out, "profile.%s: %s\n",
                      cfg->browser_profiles[i].name,
                      cfg->browser_profiles[i].user_data_dir);
    }
    if (tether_browser_profiles_share_dir(cfg))
        sb_puts(out, "profiles_warning: two profiles name the same "
                     "user-data dir; their storage is NOT isolated "
                     "until the owner gives them different dirs\n");
    sb_puts(out, "actuation: devtools-cdp\n");
    {
        char host[128];
        int port;
        tether_browser_cdp_addr(host, sizeof host, &port);
        sb_printf(out, "cdp_endpoint: %s:%d\n", host, port);
    }
    sb_printf(out, "cdp_connected: %s\n", g_cdp_up ? "yes" : "no");
    for (int i = 0; i < g_dl_count; i++)
        sb_printf(out, "download: %s %s %.0f/%.0f bytes\n",
                  g_dls[i].filename[0] ? g_dls[i].filename : "(unnamed)",
                  g_dls[i].state, g_dls[i].received, g_dls[i].total);
    return 0;
}

/* ---------------- browser_open (F-11, F-12) ---------------- */

static int tool_open(TetherConfig *cfg, const char *origin,
                     const Json *args, StrBuf *out,
                     char *summary, size_t summary_len) {
    const char *url = json_get_string(args, "url", NULL);
    const char *profile_name = json_get_string(args, "profile", NULL);
    if (!url || !*url) {
        sb_puts(out, "browser_open: missing required argument 'url'.");
        return 1;
    }
    if (summary) {
        char one[TETHER_PATH_MAX];
        tether_oneline(one, sizeof one, url, 300);
        snprintf(summary, summary_len, "browser_open %s", one);
    }
    if (!tether_browser_url_valid(url)) {
        sb_printf(out,
                  "browser_open: '%s' is not an openable URL. Only "
                  "http:// and https:// URLs with a host, and no "
                  "spaces or quotes, are opened.", url);
        return 1;
    }
    char subject[TETHER_PATH_MAX + 32];
    {
        char one[TETHER_PATH_MAX];
        tether_oneline(one, sizeof one, url, 300);
        snprintf(subject, sizeof subject, "browser_open %s", one);
    }
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (!takeover_or_explain("browser_open", out)) return 1;

    const TetherBrowserProfile *profile = NULL;
    if (profile_name && *profile_name) {
        profile = tether_browser_find_profile(cfg, profile_name);
        if (!profile) {
            sb_printf(out,
                      "browser_open: no browser profile named '%s' is "
                      "configured. Profiles are browser_profile.<name> "
                      "lines in tether.conf.", profile_name);
            return 1;
        }
    }

    /* First path: a DevTools endpoint already answers (a
     * Tether-launched instance from an earlier open, or a
     * browser the owner started with --remote-debugging-port).
     * Attach and navigate: the page is driven from here. */
    char err[256];
    if (cdp_ensure(cfg, err, sizeof err)) {
        char nav_err[256];
        if (!cdp_navigate(url, nav_err, sizeof nav_err)) {
            sb_printf(out, "browser_open: %s. No page was opened.",
                      nav_err);
            return 1;
        }
        snprintf(g_profile, sizeof g_profile, "%s",
                 profile ? profile->name : "");
        if (profile) {
            sb_printf(out,
                      "browser_open: opened %s via the DevTools endpoint "
                      "at %s:%d. Note: the endpoint was already running, "
                      "so profile '%s' names the Tether-side selection; "
                      "its user-data dir applies when the Tether launches "
                      "the browser.\n",
                      g_url, g_cdp_host, g_cdp_port, profile->name);
        } else {
            sb_printf(out, "browser_open: opened %s via the DevTools "
                           "endpoint at %s:%d.\n",
                      g_url, g_cdp_host, g_cdp_port);
        }
        return 0;
    }

#ifndef _WIN32
    (void)profile;
    return unavailable(out, "browser_open");
#else
    /* Windows launch path: a direct process creation, never a
     * shell. The launch carries --remote-debugging-port so the
     * instance it starts is the instance the CDP layer then
     * drives, the profile's --user-data-dir (F-12), and the
     * downloads dir (F-13) when configured. Without a configured
     * browser_exe the system URL handler is asked through
     * rundll32; no debugging port can be requested there, the
     * profile cannot be applied, and the result says so. */
    {
        char host[128];
        int port;
        tether_browser_cdp_addr(host, sizeof host, &port);
        char cmd[TETHER_PATH_MAX * 3 + 512];
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        memset(&pi, 0, sizeof pi);
        BOOL ok;
        if (cfg->browser_exe[0]) {
            int n = snprintf(cmd, sizeof cmd, "\"%s\" --remote-debugging-port=%d",
                             cfg->browser_exe, port);
            if (profile && n > 0 && (size_t)n < sizeof cmd)
                n += snprintf(cmd + n, sizeof cmd - (size_t)n,
                              " --user-data-dir=\"%s\"",
                              profile->user_data_dir);
            if (cfg->browser_downloads_root[0] && n > 0 &&
                (size_t)n < sizeof cmd)
                n += snprintf(cmd + n, sizeof cmd - (size_t)n,
                              " --download-default-directory=\"%s\"",
                              cfg->browser_downloads_root);
            if (n > 0 && (size_t)n < sizeof cmd)
                snprintf(cmd + n, sizeof cmd - (size_t)n, " \"%s\"", url);
            ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL,
                                &si, &pi);
        } else {
            snprintf(cmd, sizeof cmd,
                     "rundll32.exe url.dll,FileProtocolHandler \"%s\"", url);
            ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL,
                                &si, &pi);
        }
        if (!ok) {
            sb_printf(out,
                      "browser_open: the browser could not be started "
                      "(Windows error %lu). No page was opened.",
                      (unsigned long)GetLastError());
            return 1;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        g_open = 1;
        snprintf(g_url, sizeof g_url, "%s", url);
        snprintf(g_profile, sizeof g_profile, "%s",
                 profile ? profile->name : "");
        /* The launched instance needs a moment to open its
         * debugging port; poll briefly so inspect/act work from
         * the very next call when they can. */
        int driven = 0;
        if (cfg->browser_exe[0]) {
            for (int i = 0; i < 12 && !driven; i++) {
                char e2[128];
                if (cdp_ensure(cfg, e2, sizeof e2)) driven = 1;
                else Sleep(250);
            }
        }
        if (profile) {
            sb_printf(out, "browser_open: opened %s under profile '%s'%s.\n",
                      url, profile->name,
                      driven ? " (DevTools endpoint live)" : "");
        } else if (cfg->browser_exe[0]) {
            sb_printf(out, "browser_open: opened %s (default profile)%s.\n",
                      url, driven ? " (DevTools endpoint live)" : "");
        } else {
            sb_printf(out,
                      "browser_open: asked the system browser to open %s. No "
                      "browser_exe is configured, so no named profile was "
                      "applied and no DevTools endpoint was requested.\n",
                      url);
        }
        return 0;
    }
#endif
}

/* ---------------- browser_inspect / browser_act (F-11 over CDP) ------- */

/* The in-page snapshot expression: title, final URL, ready
 * state, a whitespace-collapsed visible-text excerpt, and up
 * to 40 interactive elements with the simplest selector that
 * names each (tag#id, tag[name=...], or tag.class.chain) plus
 * a label (an input's current value, else its text). Returns
 * one string of "key: value" lines. */
static const char INSPECT_JS[] =
    "(function(){"
    "var lines=[];"
    "lines.push('title: '+(document.title||''));"
    "lines.push('url: '+location.href);"
    "lines.push('ready: '+document.readyState);"
    "var t=document.body?document.body.innerText:'';"
    "t=(t||'').replace(/\\s+/g,' ').slice(0,1500);"
    "lines.push('text: '+t);"
    "lines.push('elements:');"
    "var els=document.querySelectorAll("
    "'a,button,input,select,textarea,[role=\"button\"]');"
    "var n=0;"
    "for(var i=0;i<els.length&&n<40;i++){"
    "var el=els[i];"
    "var sel=el.tagName.toLowerCase();"
    "if(el.id){sel+='#'+el.id;}"
    "else if(el.getAttribute('name')){"
    "sel+='[name=\"'+el.getAttribute('name')+'\"]';}"
    "else if(el.className&&typeof el.className==='string'"
    "&&el.className.trim()){"
    "sel+='.'+el.className.trim().split(/\\s+/).join('.');}"
    "var label='';"
    "if(el.tagName==='INPUT'||el.tagName==='TEXTAREA'"
    "||el.tagName==='SELECT'){"
    "label='value=\"'+(el.value||'')+'\"';}"
    "else{"
    "label=(el.innerText||el.textContent||'')"
    ".replace(/\\s+/g,' ').slice(0,60);}"
    "lines.push('- '+sel+' '+label);"
    "n++;"
    "}"
    "return lines.join('\\n');"
    "})()";

static int tool_inspect(TetherConfig *cfg, const char *origin,
                        StrBuf *out, char *summary, size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "browser_inspect");
    if (!gate_or_explain(cfg, origin, "browser_inspect", out)) return 1;
    if (!takeover_or_explain("browser_inspect", out)) return 1;
    if (!g_open) {
        sb_puts(out, "browser_inspect: no page has been opened through "
                     "the Tether in this server session.");
        return 1;
    }
    char err[256];
    if (!cdp_ensure(cfg, err, sizeof err)) {
        sb_printf(out,
                  "browser_inspect: page content is not available: %s. "
                  "The Tether will not fabricate the content of %s.",
                  err, g_url);
        return 1;
    }
    static char snapshot[8192];
    if (!cdp_eval_str(INSPECT_JS, snapshot, sizeof snapshot,
                      err, sizeof err)) {
        sb_printf(out, "browser_inspect: %s.", err);
        return 1;
    }
    sb_printf(out, "%s\n", snapshot);
    return 0;
}

static int tool_act(TetherConfig *cfg, const char *origin,
                    const Json *args, StrBuf *out,
                    char *summary, size_t summary_len) {
    const char *action = json_get_string(args, "action", NULL);
    if (!action || !*action) {
        sb_puts(out, "browser_act: missing required argument 'action' "
                     "(navigate, click, or type).");
        return 1;
    }
    char subject[TETHER_PATH_MAX + 64];
    const char *nav_url = NULL;
    const char *selector = NULL;
    const char *type_text = NULL;
    if (strcmp(action, "navigate") == 0) {
        nav_url = json_get_string(args, "url", NULL);
        if (!nav_url || !tether_browser_url_valid(nav_url)) {
            sb_puts(out, "browser_act: navigate needs a valid http(s) "
                         "'url' (browser_open's rule).");
            return 1;
        }
        char one[TETHER_PATH_MAX];
        tether_oneline(one, sizeof one, nav_url, 300);
        snprintf(subject, sizeof subject, "browser_act_navigate %s", one);
        if (summary) snprintf(summary, summary_len, "%s", subject);
    } else if (strcmp(action, "click") == 0) {
        selector = json_get_string(args, "selector", NULL);
        if (!selector || !*selector) {
            sb_puts(out, "browser_act: click needs a 'selector'.");
            return 1;
        }
        char one[256];
        tether_oneline(one, sizeof one, selector, 200);
        snprintf(subject, sizeof subject, "browser_act_click %s", one);
        if (summary) snprintf(summary, summary_len, "%s", subject);
    } else if (strcmp(action, "type") == 0) {
        selector = json_get_string(args, "selector", NULL);
        type_text = json_get_string(args, "text", NULL);
        if (!selector || !*selector || !type_text) {
            sb_puts(out, "browser_act: type needs a 'selector' and 'text'.");
            return 1;
        }
        char one[256];
        tether_oneline(one, sizeof one, selector, 200);
        /* The text itself is never in the subject or summary. */
        snprintf(subject, sizeof subject, "browser_act_type %s (%zu bytes)",
                 one, strlen(type_text));
        if (summary) snprintf(summary, summary_len, "%s", subject);
    } else {
        sb_printf(out, "browser_act: unknown action '%s' (navigate, "
                       "click, or type).", action);
        return 1;
    }
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (!takeover_or_explain("browser_act", out)) return 1;

    char err[256];
    if (!cdp_ensure(cfg, err, sizeof err)) {
        sb_printf(out,
                  "browser_act: no action was taken: %s.", err);
        return 1;
    }

    if (nav_url) {
        if (!cdp_navigate(nav_url, err, sizeof err)) {
            sb_printf(out, "browser_act: navigate failed: %s.", err);
            return 1;
        }
        sb_printf(out, "browser_act: navigated to %s.\n", g_url);
        return 0;
    }

    if (strcmp(action, "click") == 0) {
        StrBuf expr;
        sb_init(&expr);
        sb_puts(&expr,
                "(function(){var el=document.querySelector(");
        sb_put_json_string(&expr, selector);
        sb_puts(&expr,
                ");if(!el){return 'not-found';}"
                "el.scrollIntoView({block:'center'});"
                "el.click();return 'clicked';})()");
        char res[128];
        int ok = cdp_eval_str(expr.buf, res, sizeof res, err, sizeof err);
        sb_free(&expr);
        if (!ok) {
            sb_printf(out, "browser_act: click failed: %s.", err);
            return 1;
        }
        if (strcmp(res, "not-found") == 0) {
            sb_printf(out,
                      "browser_act: no element matches selector '%s' on "
                      "the current page. No action was taken.", selector);
            return 1;
        }
        cdp_pump_now();
        sb_printf(out, "browser_act: clicked %s.\n", selector);
        return 0;
    }

    /* type: focus the element through the page, then insert the
     * text at the protocol level (Input.insertText), which is
     * what a keyboard delivers to the focused element. */
    {
        StrBuf expr;
        sb_init(&expr);
        sb_puts(&expr,
                "(function(){var el=document.querySelector(");
        sb_put_json_string(&expr, selector);
        sb_puts(&expr,
                ");if(!el){return 'not-found';}"
                "el.focus();return 'focused';})()");
        char res[128];
        int ok = cdp_eval_str(expr.buf, res, sizeof res, err, sizeof err);
        sb_free(&expr);
        if (!ok) {
            sb_printf(out, "browser_act: type failed: %s.", err);
            return 1;
        }
        if (strcmp(res, "not-found") == 0) {
            sb_printf(out,
                      "browser_act: no element matches selector '%s' on "
                      "the current page. No action was taken.", selector);
            return 1;
        }
        StrBuf p;
        sb_init(&p);
        sb_puts(&p, "{\"text\":");
        sb_put_json_string(&p, type_text);
        sb_putc(&p, '}');
        Json *root = NULL;
        ok = cdp_call("Input.insertText", p.buf, g_cdp_session, &root);
        sb_free(&p);
        if (ok) {
            const Json *r = cdp_result(root, err, sizeof err);
            if (!r) ok = 0;
            json_free(root);
        }
        if (!ok) {
            sb_printf(out, "browser_act: type failed: %s.", err);
            return 1;
        }
        sb_printf(out, "browser_act: typed %zu bytes into %s.\n",
                  strlen(type_text), selector);
        return 0;
    }
}

/* ---------------- browser_takeover (U-11) ---------------- */

static int tool_takeover(TetherConfig *cfg, const char *origin,
                         const Json *args, StrBuf *out,
                         char *summary, size_t summary_len) {
    const char *action = json_get_string(args, "action", NULL);
    if (!action || (strcmp(action, "takeover") != 0 &&
                    strcmp(action, "resume") != 0)) {
        sb_puts(out, "browser_takeover: 'action' must be \"takeover\" "
                     "or \"resume\".");
        return 1;
    }
    int resume = strcmp(action, "resume") == 0;
    const char *subject = resume ? "browser_resume" : "browser_takeover";
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (resume) {
        int was = g_takeover;
        g_takeover = 0;
        sb_printf(out, was
                  ? "browser_takeover: user control ended; agent browser "
                    "control is resumed (explicit resume).\n"
                  : "browser_takeover: agent browser control was not "
                    "paused; it remains active.\n");
    } else {
        int was = g_takeover;
        g_takeover = 1;
        sb_printf(out, was
                  ? "browser_takeover: browser control is already with "
                    "the user; agent control remains paused.\n"
                  : "browser_takeover: the user has taken over browser "
                    "control; agent browser control is paused until an "
                    "explicit resume.\n");
    }
    return 0;
}

/* ---------------- registration + dispatch ---------------- */

const char TETHER_BROWSER_TOOLS_JSON[] =
    "["
    "{\"name\":\"browser_open\","
    "\"description\":\"Open a page in the workstation's browser (optionally under a named browser_profile from tether.conf, F-12). Only http(s) URLs. Governed by the permission model (gate subject 'browser_open <url>') and paused while a user takeover (U-11) is active. The Tether has no embedded renderer; it drives the workstation's own Chromium-family browser over the DevTools protocol: when a DevTools endpoint answers (a Tether-launched instance, or one started with --remote-debugging-port) the page is navigated there; otherwise on Windows the configured browser is launched with a debugging port requested.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"url\":{\"type\":\"string\",\"description\":\"The http(s) URL to open.\"},"
    "\"profile\":{\"type\":\"string\",\"description\":\"Optional named browser profile from tether.conf.\"}"
    "},\"required\":[\"url\"]}},"
    "{\"name\":\"browser_status\","
    "\"description\":\"Report the Tether-side browser state: open page and profile, takeover state (U-11), the downloads root (F-13) and whether it is a configured file root, the configured profiles (F-12), the DevTools (CDP) endpoint and connection state, and tracked downloads. Gate subject 'browser_status'.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{},\"required\":[]}},"
    "{\"name\":\"browser_inspect\","
    "\"description\":\"Inspect the open page's content over the DevTools protocol: title, final URL, ready state, a visible-text excerpt, and the page's interactive elements with selectors. Gate subject 'browser_inspect'. Reports plainly when no DevTools endpoint answers rather than fabricating content.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{},\"required\":[]}},"
    "{\"name\":\"browser_act\","
    "\"description\":\"Act on the open page over the DevTools protocol: navigate, click, or type. Each action class is its own gate subject ('browser_act_navigate <url>', 'browser_act_click <selector>', 'browser_act_type <selector> (<n> bytes)'; typed text is never in a subject or summary). Click resolves the selector in the page and clicks it; type focuses the element and inserts the text at the protocol level.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"action\":{\"type\":\"string\",\"description\":\"navigate, click, or type.\"},"
    "\"url\":{\"type\":\"string\",\"description\":\"For navigate: the http(s) URL.\"},"
    "\"selector\":{\"type\":\"string\",\"description\":\"For click/type: the page element selector.\"},"
    "\"text\":{\"type\":\"string\",\"description\":\"For type: the text to enter (never journaled; only its byte count is).\"}"
    "},\"required\":[\"action\"]}},"
    "{\"name\":\"browser_takeover\","
    "\"description\":\"User takeover of browser control (U-11): action 'takeover' pauses agent browser control (gate subject 'browser_takeover'); action 'resume' is the explicit resumption (gate subject 'browser_resume'). While paused, browser_open/inspect/act refuse.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"action\":{\"type\":\"string\",\"description\":\"takeover or resume.\"}"
    "},\"required\":[\"action\"]}}"
    "]";

int tether_browser_register(void) { return 5; }

int tether_browser_tool_call(TetherConfig *cfg, const char *origin,
                             const char *name, const Json *args,
                             StrBuf *out,
                             char *summary, size_t summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;
    if (strcmp(name, "browser_open") == 0)
        return tool_open(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "browser_status") == 0)
        return tool_status(cfg, origin, out, summary, summary_len);
    if (strcmp(name, "browser_inspect") == 0)
        return tool_inspect(cfg, origin, out, summary, summary_len);
    if (strcmp(name, "browser_act") == 0)
        return tool_act(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "browser_takeover") == 0)
        return tool_takeover(cfg, origin, args, out, summary, summary_len);
    return -1;
}
