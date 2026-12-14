/* proxy.h - the bench's only road out (docs/CHAT-SPAN.md
 * section 5.2): HTTP CONNECT through the runtime proxy, the proxy
 * endpoint taken from config (`env3130` reads $HTTPS_PROXY and
 * changes only its port to 3130; an explicit host:port overrides;
 * `off` is bench-local tests only and is journaled at every
 * start). TCP only; no ICMP or UDP probes anywhere. */
#ifndef TETHER_BRIDGE_PROXY_H
#define TETHER_BRIDGE_PROXY_H

#include "config.h"

/* Connect to host:port (host is a dotted-quad IPv4 address),
 * through the configured proxy when enabled. timeout_ms bounds
 * each wait; callers pass >= 120000 for a first attempt to a new
 * address (the proxy approval pause is not a failure, section
 * 2.2). Returns the connected fd, or -1 with a plain-language
 * reason in err. */
int proxy_connect(const BridgeConfig *cfg, const char *host, int port,
                  int timeout_ms, char *err, size_t err_len);

/* Write all bytes; 1 on success. */
int net_send_all(int fd, const char *buf, size_t len);

#endif
