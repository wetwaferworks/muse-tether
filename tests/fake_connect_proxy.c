/* fake_connect_proxy.c - minimal HTTP CONNECT proxy for the
 * F-06.2 bench smoke (bench tooling; not part of the product).
 *
 * Stands in for the runtime proxy of docs/TAILNET-CLIENT.md
 * section 3 (port 3130 on the real path) so the client's CONNECT
 * shape is exercised over real TCP on loopback: accepts one
 * CONNECT, dials the target, answers 200, then relays bytes in
 * both directions until either side closes. It implements the
 * proxy protocol shape only; it is not a general proxy.
 *
 * Usage: fake_connect_proxy <listen-port>  (binds 127.0.0.1) */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct { int from, to; } Relay;

static void *relay(void *arg) {
    Relay *r = (Relay *)arg;
    char buf[16384];
    ssize_t n;
    while ((n = recv(r->from, buf, sizeof buf, 0)) > 0) {
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = send(r->to, buf + off, (size_t)n - off, MSG_NOSIGNAL);
            if (w <= 0) goto out;
            off += (size_t)w;
        }
    }
out:
    shutdown(r->to, SHUT_WR);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: fake_connect_proxy <listen-port>\n");
        return 2;
    }
    int port = atoi(argv[1]);
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return 1;
    int on = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((unsigned short)port);
    if (bind(ls, (struct sockaddr *)&addr, sizeof addr) != 0) return 1;
    if (listen(ls, 4) != 0) return 1;

    int client = accept(ls, NULL, NULL);
    if (client < 0) return 1;

    /* Read the CONNECT request line + headers (up to blank line). */
    char req[4096];
    size_t len = 0;
    while (len < sizeof req - 1) {
        char c;
        ssize_t n = recv(client, &c, 1, 0);
        if (n <= 0) return 1;
        req[len++] = c;
        if (len >= 4 && memcmp(req + len - 4, "\r\n\r\n", 4) == 0) break;
    }
    req[len] = '\0';
    char host[256];
    int tport = 0;
    if (sscanf(req, "CONNECT %255[^:]:%d", host, &tport) != 2) return 1;

    struct sockaddr_in target;
    memset(&target, 0, sizeof target);
    target.sin_family = AF_INET;
    target.sin_port = htons((unsigned short)tport);
    if (inet_pton(AF_INET, host, &target.sin_addr) != 1) return 1;
    int upstream = socket(AF_INET, SOCK_STREAM, 0);
    if (upstream < 0) return 1;
    if (connect(upstream, (struct sockaddr *)&target, sizeof target) != 0)
        return 1;
    const char *ok = "HTTP/1.1 200 Connection Established\r\n\r\n";
    if (send(client, ok, strlen(ok), MSG_NOSIGNAL) < 0) return 1;

    Relay a = {client, upstream}, b = {upstream, client};
    pthread_t ta, tb;
    pthread_create(&ta, NULL, relay, &a);
    pthread_create(&tb, NULL, relay, &b);
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
    close(client);
    close(upstream);
    close(ls);
    return 0;
}
