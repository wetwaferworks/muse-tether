/* test_browser_ws.c - regression tests for the WebSocket
 * layer inside server/browser.c (the CDP transport), from the
 * Dec 14 server review of the new implementations.
 *
 * The WS functions are static, so this file includes browser.c
 * in its own translation unit (it is NOT linked against
 * browser.o) and drives the layer over socketpairs and a
 * loopback listener:
 *  - a single frame announcing more than WS_MSG_MAX marks the
 *    transport dead (before the fix, the caller re-parsed the
 *    same header on every call, each failing instantly, the
 *    calling loop spun until its deadline, and the session was
 *    never closed)
 *  - a message fragmented past WS_MSG_MAX is cut off at the
 *    cap and marks the transport dead (before the fix, the
 *    assembly buffer grew without limit: 9.5 MiB of fragments
 *    were assembled against an 8 MiB cap)
 *  - a handshake peer that sends a bufferful of bytes with no
 *    header terminator fails the connect (before the fix, a
 *    one-byte heap overflow, ASan-verified at the NUL write,
 *    and then an endless loop)
 *  - the healthy paths still work: a real 101 handshake with a
 *    correct Sec-WebSocket-Accept connects, a whole message
 *    arrives, a fragmented message reassembles, a ping is
 *    answered with a pong
 *
 * A watchdog bounds the run: against the pre-fix code the
 * handshake case hangs, and the watchdog turns that into a
 * failure instead of a stuck build check. POSIX only; the
 * Windows build of this test is a no-op (the WS layer's live
 * Windows proof is the workstation's, like the rest of the
 * browser area). */
#ifdef _WIN32
#include <stdio.h>
int main(void) {
    printf("test_browser_ws: skipped on Windows\n");
    return 0;
}
#else
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "../server/browser.c"

static int g_fail = 0, g_pass = 0;
static void check(int cond, const char *label) {
    if (cond) { g_pass++; printf("PASS: %s\n", label); }
    else { g_fail++; printf("FAIL: %s\n", label); }
}

static void on_alarm(int sig) {
    (void)sig;
    const char msg[] = "FAIL: watchdog fired (a case hung)\n";
    (void)!write(2, msg, sizeof msg - 1);
    _exit(1);
}

static void msleep(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void put_frame_hdr(int fd, int fin, int opcode,
                          unsigned long long len) {
    unsigned char h[10];
    h[0] = (unsigned char)((fin ? 0x80 : 0) | (opcode & 0x0F));
    size_t n;
    if (len < 126) {
        h[1] = (unsigned char)len;
        n = 2;
    } else if (len <= 0xFFFF) {
        h[1] = 126;
        h[2] = (unsigned char)(len >> 8);
        h[3] = (unsigned char)len;
        n = 4;
    } else {
        h[1] = 127;
        for (int i = 0; i < 8; i++)
            h[2 + i] = (unsigned char)(len >> (56 - 8 * i));
        n = 10;
    }
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, h + off, n - off);
        if (w <= 0) return;
        off += (size_t)w;
    }
}

static void put_bytes(int fd, const void *buf, size_t n) {
    const unsigned char *p = (const unsigned char *)buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) return;
        p += (size_t)w;
        n -= (size_t)w;
    }
}

static void ws_reset(int fd) {
    g_ws = fd;
    g_rx_len = 0;
    g_ws_dead = 0;
    fr_reset();
}

/* ---- case 1: an oversized single frame ---- */
static void test_oversize_frame(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        check(0, "ws: socketpair (oversize)");
        return;
    }
    ws_reset(sv[0]);
    put_frame_hdr(sv[1], 1, 0x1, 9ull * 1024 * 1024);
    char *m = ws_recv_message(300);
    check(m == NULL, "ws: an oversized frame yields no message");
    check(g_ws_dead == 1,
          "ws: an oversized frame marks the transport dead");
    close(sv[0]);
    close(sv[1]);
}

/* ---- case 2: a message fragmented past the cap ---- */
static void *frag_writer(void *arg) {
    int fd = *(int *)arg;
    static unsigned char chunk[65536];
    memset(chunk, 'A', sizeof chunk);
    put_frame_hdr(fd, 0, 0x1, sizeof chunk);
    put_bytes(fd, chunk, sizeof chunk);
    size_t total = sizeof chunk;
    while (total < 9500 * 1024) {
        put_frame_hdr(fd, 0, 0x0, sizeof chunk);
        put_bytes(fd, chunk, sizeof chunk);
        total += sizeof chunk;
    }
    return NULL; /* socket stays open; no FIN ever arrives */
}

static void test_fragment_flood(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        check(0, "ws: socketpair (flood)");
        return;
    }
    ws_reset(sv[0]);
    pthread_t th;
    pthread_create(&th, NULL, frag_writer, &sv[1]);
    long t0 = now_ms();
    char *m = ws_recv_message(4000);
    long took = now_ms() - t0;
    check(m == NULL, "ws: an endless fragmented message yields nothing");
    check(g_ws_dead == 1,
          "ws: a message past the cap marks the transport dead");
    check(g_asm_len <= WS_MSG_MAX,
          "ws: assembly never grows past the message cap");
    check(took < 3500,
          "ws: the flood is cut off, not waited out to the deadline");
    /* Stop the writer before closing anything: it is blocked
     * writing to a socket whose peer is about to vanish. */
    pthread_cancel(th);
    pthread_join(th, NULL);
    close(sv[0]);
    close(sv[1]);
}

/* ---- case 3: a handshake peer with no header terminator ---- */
static void *junk_server(void *arg) {
    int ls = *(int *)arg;
    int c = accept(ls, NULL, NULL);
    if (c >= 0) {
        char req[2048];
        ssize_t r = read(c, req, sizeof req);
        (void)r;
        static char junk[20000];
        memset(junk, 'A', sizeof junk);
        put_bytes(c, junk, sizeof junk); /* no \r\n\r\n anywhere */
        sleep(2);
        close(c);
    }
    return NULL;
}

static int make_listener(int *port_out) {
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return -1;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    a.sin_port = 0;
    if (bind(ls, (struct sockaddr *)&a, sizeof a) != 0 ||
        listen(ls, 1) != 0) {
        close(ls);
        return -1;
    }
    socklen_t alen = sizeof a;
    getsockname(ls, (struct sockaddr *)&a, &alen);
    *port_out = ntohs(a.sin_port);
    return ls;
}

static void test_junk_handshake(void) {
    int port = 0;
    int ls = make_listener(&port);
    if (ls < 0) {
        check(0, "ws: listener (junk handshake)");
        return;
    }
    pthread_t th;
    pthread_create(&th, NULL, junk_server, &ls);
    int ok = ws_connect("127.0.0.1", port, "/devtools/page/x");
    check(ok == 0,
          "ws: header junk without a terminator fails the handshake");
    check(g_ws == BSOCK_INVALID,
          "ws: a failed handshake leaves no socket behind");
    pthread_join(th, NULL);
    close(ls);
}

/* ---- case 4: the healthy handshake and message flow ---- */
static volatile int g_pong_seen = 0;

static void *good_server(void *arg) {
    int ls = *(int *)arg;
    int c = accept(ls, NULL, NULL);
    if (c < 0) return NULL;
    char req[2048];
    size_t used = 0;
    req[0] = '\0';
    while (used < sizeof req - 1 &&
           !strstr(req, "\r\n\r\n")) {
        ssize_t r = read(c, req + used, sizeof req - 1 - used);
        if (r <= 0) { close(c); return NULL; }
        used += (size_t)r;
        req[used] = '\0';
    }
    const char *kp = strstr(req, "Sec-WebSocket-Key: ");
    if (!kp) { close(c); return NULL; }
    kp += strlen("Sec-WebSocket-Key: ");
    char key[64];
    size_t kl = strcspn(kp, "\r\n");
    if (kl >= sizeof key) { close(c); return NULL; }
    memcpy(key, kp, kl);
    key[kl] = '\0';
    char accept[64];
    if (!tether_browser_ws_accept(key, accept, sizeof accept)) {
        close(c);
        return NULL;
    }
    char resp[512];
    snprintf(resp, sizeof resp,
             "HTTP/1.1 101 Switching Protocols\r\n"
             "Upgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
    put_bytes(c, resp, strlen(resp));
    /* one whole message */
    put_frame_hdr(c, 1, 0x1, 8);
    put_bytes(c, "hello-ws", 8);
    /* one fragmented message: "frag" + "mented" */
    put_frame_hdr(c, 0, 0x1, 4);
    put_bytes(c, "frag", 4);
    put_frame_hdr(c, 1, 0x0, 6);
    put_bytes(c, "mented", 6);
    /* a ping; the client must answer with a pong */
    put_frame_hdr(c, 1, 0x9, 2);
    put_bytes(c, "pi", 2);
    /* client frames are masked: 2 header bytes, 4 mask bytes,
     * then the payload XORed with the mask. The whole pong is
     * 8 bytes for a 2-byte payload. */
    unsigned char fr[8];
    size_t got = 0;
    while (got < sizeof fr) {
        ssize_t r = read(c, fr + got, sizeof fr - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    if (got == sizeof fr && (fr[0] & 0x0F) == 0xA &&
        (unsigned char)(fr[6] ^ fr[2]) == 'p' &&
        (unsigned char)(fr[7] ^ fr[3]) == 'i')
        g_pong_seen = 1;
    sleep(1);
    close(c);
    return NULL;
}

static void test_good_handshake(void) {
    int port = 0;
    int ls = make_listener(&port);
    if (ls < 0) {
        check(0, "ws: listener (good handshake)");
        return;
    }
    pthread_t th;
    pthread_create(&th, NULL, good_server, &ls);
    int ok = ws_connect("127.0.0.1", port, "/devtools/page/x");
    check(ok == 1, "ws: a correct 101 handshake connects");
    if (ok) {
        char *m = ws_recv_message(2000);
        check(m && strcmp(m, "hello-ws") == 0,
              "ws: a whole message arrives intact");
        free(m);
        m = ws_recv_message(2000);
        check(m && strcmp(m, "fragmented") == 0,
              "ws: a fragmented message reassembles");
        free(m);
        /* the ping is answered while waiting for more */
        m = ws_recv_message(600);
        check(m == NULL, "ws: a ping is not delivered as a message");
        int waited = 0;
        while (!g_pong_seen && waited < 2000) {
            msleep(50);
            waited += 50;
        }
        check(g_pong_seen, "ws: the ping was answered with a pong");
        cdp_close();
    }
    pthread_join(th, NULL);
    close(ls);
}

int main(void) {
    signal(SIGALRM, on_alarm);
    /* The flood case ends with a writer thread pushing on a
     * socket whose peer has gone away; the product ignores
     * SIGPIPE for the same reason (a dead peer is an error
     * return, not a process death). */
    signal(SIGPIPE, SIG_IGN);
    alarm(30);
    test_oversize_frame();
    test_fragment_flood();
    test_junk_handshake();
    test_good_handshake();
    alarm(0);
    printf("test_browser_ws: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
#endif /* _WIN32 */
