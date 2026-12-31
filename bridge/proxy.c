#define _POSIX_C_SOURCE 200809L
/* proxy.c - see proxy.h. */
#include "proxy.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "toolproto.h"

int net_send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        sent += (size_t)n;
    }
    return 1;
}

static int tcp_connect_host(const char *host, int port, int timeout_ms, char *err, size_t err_len) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", port);
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host, portstr, &hints, &res);
    if (gai != 0 || !res) {
        snprintf(err, err_len, "could not resolve %s", host);
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        /* Non-blocking connect with a poll wait, then back to blocking. */
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            struct pollfd p = { .fd = fd, .events = POLLOUT };
            r = poll(&p, 1, timeout_ms);
            if (r > 0) {
                int soerr = 0;
                socklen_t sl = sizeof soerr;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
                r = soerr == 0 ? 0 : -1;
                if (r < 0) errno = soerr;
            } else r = -1;
        }
        fcntl(fd, F_SETFL, flags);
        if (r == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) snprintf(err, err_len, "could not connect to %s:%d (%s)", host, port, strerror(errno));
    return fd;
}

/* Parse "http://host:port", "host:port", or "host" out of a proxy
 * value. Returns 1 and fills host/port (port -1 when absent). */
static int parse_proxy_value(const char *value, char *host, size_t host_len, int *port) {
    const char *p = value;
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strncmp(p, "https://", 8) == 0) p += 8;
    const char *slash = strchr(p, '/');
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%.*s", slash ? (int)(slash - p) : (int)strlen(p), p);
    /* Drop any userinfo. */
    char *at = strrchr(tmp, '@');
    if (at) memmove(tmp, at + 1, strlen(at + 1) + 1);
    char *colon = strrchr(tmp, ':');
    *port = -1;
    if (colon) { *port = atoi(colon + 1); *colon = '\0'; }
    snprintf(host, host_len, "%.*s", (int)host_len - 1, tmp);
    return host[0] != '\0';
}

int proxy_connect(const BridgeConfig *cfg, const char *host, int port,
                  int timeout_ms, char *err, size_t err_len) {
    if (err_len) err[0] = '\0';
    if (cfg->proxy_mode == PROXY_OFF) {
        return tcp_connect_host(host, port, timeout_ms, err, err_len);
    }
    char phost[256];
    int pport = 3130;
    if (cfg->proxy_mode == PROXY_EXPLICIT) {
        if (!parse_proxy_value(cfg->proxy_explicit, phost, sizeof phost, &pport) || pport <= 0) {
            snprintf(err, err_len, "the configured proxy '%s' is not in host:port form", cfg->proxy_explicit);
            return -1;
        }
    } else { /* env3130: $HTTPS_PROXY with only its port changed to 3130 */
        const char *env = getenv("HTTPS_PROXY");
        if (!env || !*env) env = getenv("https_proxy");
        if (!env || !*env) {
            snprintf(err, err_len, "proxy=env3130 but HTTPS_PROXY is not set in the bridge's environment");
            return -1;
        }
        int ignored = -1;
        if (!parse_proxy_value(env, phost, sizeof phost, &ignored)) {
            snprintf(err, err_len, "HTTPS_PROXY is not in a form the bridge can use");
            return -1;
        }
        pport = 3130;
    }
    int fd = tcp_connect_host(phost, pport, timeout_ms, err, err_len);
    if (fd < 0) return -1;
    char req[512];
    int rn = snprintf(req, sizeof req, "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n", host, port, host, port);
    if (!net_send_all(fd, req, (size_t)rn)) {
        snprintf(err, err_len, "could not send CONNECT to the proxy");
        close(fd);
        return -1;
    }
    /* Read the response headers. The wait may be the per-address
     * approval pause; timeout_ms is the caller's (long) bound. */
    char resp[4096];
    size_t used = 0;
    resp[0] = '\0';
    long deadline = tp_now_ms() + timeout_ms;
    while (used + 1 < sizeof resp) {
        if (strstr(resp, "\r\n\r\n") && used >= 4) break;
        long remain = deadline - tp_now_ms();
        if (remain <= 0) {
            snprintf(err, err_len, "the proxy did not answer CONNECT within %d ms (an address approval may still be pending)", timeout_ms);
            close(fd);
            return -1;
        }
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = poll(&p, 1, (int)remain);
        if (r <= 0) {
            snprintf(err, err_len, "the proxy did not answer CONNECT within %d ms (an address approval may still be pending)", timeout_ms);
            close(fd);
            return -1;
        }
        ssize_t n = recv(fd, resp + used, sizeof resp - 1 - used, 0);
        if (n <= 0) {
            snprintf(err, err_len, "the proxy closed the connection during CONNECT");
            close(fd);
            return -1;
        }
        used += (size_t)n;
        resp[used] = '\0';
        if (strstr(resp, "\r\n\r\n")) break;
    }
    int status = 0;
    if (sscanf(resp, "HTTP/%*s %d", &status) != 1 && sscanf(resp, "HTTP/1.1 %d", &status) != 1) {
        /* sscanf with %*s above covers HTTP/1.1 200; fall through */
    }
    if (status < 200 || status >= 300) {
        snprintf(err, err_len, "the proxy refused CONNECT to %s:%d (HTTP %d)", host, port, status);
        close(fd);
        return -1;
    }
    return fd;
}
