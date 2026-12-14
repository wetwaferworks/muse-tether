/* tether-put.c - Muse Tether bench transfer client (Phase 4,
 * docs/OPENBOT-FEATURE-MAP.md row F-06.2).
 *
 * Bench-side tooling, NOT part of the Windows product build. It
 * moves one file from this machine (Elfie's bench) to a Tether
 * server (the workstation) over TCP, optionally through an HTTP
 * CONNECT proxy: the documented tailnet path is the runtime proxy
 * on port 3130 (docs/TAILNET-CLIENT.md section 3). On the wire it
 * speaks the same protocol as any Tether client: the tether/auth
 * pairing handshake first, then newline-delimited JSON-RPC, then
 * the F-06.1 transfer tools (transfer_begin / transfer_chunk /
 * transfer_finish) with the same manifest + SHA-256 discipline:
 * the whole-file hash is computed before begin, every chunk is
 * hashed, and the transfer counts as done only when the server
 * answers transfer_finish with "verified: yes".
 *
 * Pure C17, libc + POSIX sockets only. It reuses the server's
 * in-house JSON and SHA-256 (../server/json.c, ../server/sha256.c)
 * and the base64 helpers in ../server/transfer.c is NOT linked:
 * the small encoder is duplicated here so the client stays a
 * standalone bench tool with no server state.
 *
 * Usage:
 *   tether-put --host <addr> --port <n> --token <pairing token>
 *              --file <local file> --dest <remote path>
 *              [--proxy <host:port>] [--chunk-size <bytes>]
 * The token may also come from TETHER_PAIRING_TOKEN; it is never
 * printed. Exit status 0 only on a verified transfer. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../server/json.h"
#include "../server/sha256.h"

/* ---------------- base64 (encoder only) ---------------- */

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64_encode(const unsigned char *data, size_t n, char *out) {
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned int a = data[i];
        unsigned int b = (i + 1 < n) ? data[i + 1] : 0;
        unsigned int c = (i + 2 < n) ? data[i + 2] : 0;
        out[o++] = B64[a >> 2];
        out[o++] = B64[((a & 3) << 4) | (b >> 4)];
        out[o++] = (i + 1 < n) ? B64[((b & 15) << 2) | (c >> 6)] : '=';
        out[o++] = (i + 2 < n) ? B64[c & 63] : '=';
        i += 3;
    }
    out[o] = '\0';
}

/* ---------------- TCP + optional CONNECT proxy ---------------- */

static int tcp_connect(const char *host, int port) {
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return -1;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); return -1; }
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        close(fd);
        freeaddrinfo(res);
        return -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int send_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) return 0;
        off += (size_t)n;
    }
    return 1;
}

/* Buffered line reader over the socket (also absorbs any bytes
 * the proxy already sent past the CONNECT response headers). */
typedef struct {
    int fd;
    char buf[8192];
    size_t pos, len;
    int eof;
} Reader;

static int reader_fill(Reader *r) {
    if (r->pos < r->len) return 1;
    if (r->eof) return 0;
    ssize_t n = recv(r->fd, r->buf, sizeof r->buf, 0);
    if (n <= 0) { r->eof = 1; return 0; }
    r->pos = 0;
    r->len = (size_t)n;
    return 1;
}

static char *reader_line(Reader *r) {
    size_t cap = 8192, len = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    for (;;) {
        if (!reader_fill(r)) break;
        while (r->pos < r->len) {
            char c = r->buf[r->pos++];
            if (c == '\n') {
                if (len && out[len - 1] == '\r') len--;
                out[len] = '\0';
                return out;
            }
            if (len + 2 > cap) {
                cap *= 2;
                char *next = (char *)realloc(out, cap);
                if (!next) { free(out); return NULL; }
                out = next;
            }
            out[len++] = c;
        }
    }
    if (len == 0) { free(out); return NULL; }
    out[len] = '\0';
    return out;
}

/* Connect to host:port through an HTTP CONNECT proxy. Returns the
 * connected fd (positioned just past the proxy's response
 * headers, with any extra bytes kept in the Reader), or -1. */
static int connect_via_proxy(const char *proxy, const char *host, int port,
                             Reader *reader) {
    char phost[256];
    int pport = 0;
    const char *colon = strrchr(proxy, ':');
    if (!colon || colon == proxy) return -1;
    size_t hl = (size_t)(colon - proxy);
    if (hl >= sizeof phost) return -1;
    memcpy(phost, proxy, hl);
    phost[hl] = '\0';
    pport = atoi(colon + 1);
    if (pport <= 0) return -1;
    int fd = tcp_connect(phost, pport);
    if (fd < 0) return -1;
    char req[1024];
    int n = snprintf(req, sizeof req,
                     "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n",
                     host, port, host, port);
    if (!send_all(fd, req, (size_t)n)) { close(fd); return -1; }
    memset(reader, 0, sizeof *reader);
    reader->fd = fd;
    /* Read header lines until the blank line; require a 200. */
    int ok = 0, first = 1;
    char *line;
    while ((line = reader_line(reader)) != NULL) {
        if (line[0] == '\0') { free(line); break; }
        if (first) {
            if (strstr(line, " 200 ") != NULL || strstr(line, " 200\r") != NULL ||
                strstr(line, " 200") == line + strlen(line) - 4)
                ok = 1;
            first = 0;
        }
        free(line);
    }
    if (!ok) { close(fd); return -1; }
    return fd;
}

/* ---------------- JSON-RPC over the connection ---------------- */

static long g_next_id = 1;

/* Send one request line; returns the malloc'd response line. */
static char *rpc(Reader *r, const char *line) {
    if (!send_all(r->fd, line, strlen(line))) return NULL;
    if (!send_all(r->fd, "\n", 1)) return NULL;
    return reader_line(r);
}

/* Extract result.content[0].text from a response; also reports
 * isError. Returns a malloc'd string or NULL on protocol error. */
static char *response_text(const char *resp, int *is_error) {
    char err[128];
    Json *doc = json_parse(resp, err, sizeof err);
    if (!doc) return NULL;
    if (json_get(doc, "error")) {
        const Json *e = json_get(doc, "error");
        const char *msg = json_get_string(e, "message", "protocol error");
        char *copy = strdup(msg);
        json_free(doc);
        *is_error = 1;
        return copy;
    }
    const Json *result = json_get(doc, "result");
    const Json *content = result ? json_get(result, "content") : NULL;
    const Json *first = (content && content->count > 0) ? content->items[0] : NULL;
    const char *text = json_get_string(first, "text", NULL);
    const Json *ie = result ? json_get(result, "isError") : NULL;
    *is_error = (ie && ie->type == JSON_BOOL && ie->boolean) ? 1 : 0;
    char *copy = text ? strdup(text) : NULL;
    json_free(doc);
    return copy;
}

/* One tools/call; on success returns malloc'd result text. */
static char *tool_call(Reader *r, const char *name, const char *args_json) {
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"tools/call\","
                   "\"params\":{\"name\":", g_next_id++);
    sb_put_json_string(&sb, name);
    sb_puts(&sb, ",\"arguments\":");
    sb_puts(&sb, args_json);
    sb_puts(&sb, "}}");
    char *resp = rpc(r, sb.buf);
    sb_free(&sb);
    if (!resp) return NULL;
    int is_error = 0;
    char *text = response_text(resp, &is_error);
    free(resp);
    if (is_error) {
        fprintf(stderr, "tether-put: %s refused: %s\n", name,
                text ? text : "(no detail)");
        free(text);
        return NULL;
    }
    return text;
}

/* ---------------- main ---------------- */

static void usage(void) {
    fprintf(stderr,
            "usage: tether-put --host <addr> --port <n> --token <token>\n"
            "                  --file <local file> --dest <remote path>\n"
            "                  [--proxy <host:port>] [--chunk-size <bytes>]\n");
}

int main(int argc, char **argv) {
    const char *host = NULL, *file = NULL, *dest = NULL, *proxy = NULL;
    const char *token = getenv("TETHER_PAIRING_TOKEN");
    int port = 0;
    int chunk_size = 65536;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) host = argv[++i];
        else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = atoi(argv[++i]);
        else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) token = argv[++i];
        else if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) file = argv[++i];
        else if (strcmp(argv[i], "--dest") == 0 && i + 1 < argc) dest = argv[++i];
        else if (strcmp(argv[i], "--proxy") == 0 && i + 1 < argc) proxy = argv[++i];
        else if (strcmp(argv[i], "--chunk-size") == 0 && i + 1 < argc)
            chunk_size = atoi(argv[++i]);
        else { usage(); return 2; }
    }
    if (!host || port <= 0 || !token || !*token || !file || !dest) {
        usage();
        return 2;
    }
    if (chunk_size < 1024) chunk_size = 1024;
    if (chunk_size > 262144) chunk_size = 262144;

    struct stat st;
    if (stat(file, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "tether-put: '%s' is not a readable file.\n", file);
        return 1;
    }
    long long size = (long long)st.st_size;

    /* Manifest first: stream the file once for its SHA-256. */
    FILE *f = fopen(file, "rb");
    if (!f) { fprintf(stderr, "tether-put: cannot open '%s'.\n", file); return 1; }
    TetherSha256 ctx;
    tether_sha256_init(&ctx);
    unsigned char *chunk = (unsigned char *)malloc((size_t)chunk_size);
    if (!chunk) { fclose(f); return 1; }
    size_t n;
    while ((n = fread(chunk, 1, (size_t)chunk_size, f)) > 0)
        tether_sha256_update(&ctx, chunk, n);
    unsigned char digest[32];
    tether_sha256_final(&ctx, digest);
    char file_hex[65];
    tether_hex_encode(digest, 32, file_hex);

    /* Connect: directly, or through the CONNECT proxy (the
     * documented tailnet path, TAILNET-CLIENT.md section 3). */
    Reader reader;
    memset(&reader, 0, sizeof reader);
    int fd;
    if (proxy) {
        fd = connect_via_proxy(proxy, host, port, &reader);
        if (fd < 0) {
            fprintf(stderr, "tether-put: CONNECT via proxy %s to %s:%d failed.\n",
                    proxy, host, port);
            fclose(f);
            free(chunk);
            return 1;
        }
    } else {
        fd = tcp_connect(host, port);
        if (fd < 0) {
            fprintf(stderr, "tether-put: connect to %s:%d failed.\n", host, port);
            fclose(f);
            free(chunk);
            return 1;
        }
        reader.fd = fd;
    }

    int rc = 1;
    /* Pairing handshake: the first line, and the only place the
     * token is ever sent. */
    {
        StrBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tether/auth\","
                     "\"params\":{\"token\":");
        sb_put_json_string(&sb, token);
        sb_puts(&sb, "}}");
        char *resp = rpc(&reader, sb.buf);
        sb_free(&sb);
        if (!resp || strstr(resp, "\"authenticated\":true") == NULL) {
            fprintf(stderr, "tether-put: pairing handshake failed.\n");
            free(resp);
            goto done;
        }
        free(resp);
        g_next_id = 2;
    }
    {
        char *resp = rpc(&reader, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":"
                                  "\"initialize\",\"params\":{}}");
        if (!resp) goto done;
        free(resp);
        g_next_id = 3;
    }

    /* transfer_begin with the manifest. */
    {
        StrBuf args;
        sb_init(&args);
        sb_puts(&args, "{\"path\":");
        sb_put_json_string(&args, dest);
        sb_printf(&args, ",\"size\":%lld,\"sha256\":", size);
        sb_put_json_string(&args, file_hex);
        sb_printf(&args, ",\"chunk_size\":%d}", chunk_size);
        char *text = tool_call(&reader, "transfer_begin", args.buf);
        sb_free(&args);
        if (!text) goto done;
        printf("%s\n", text);
        free(text);
    }

    /* Chunks, in order, each with its own hash. */
    rewind(f);
    {
        long long index = 0;
        int failed = 0;
        while ((n = fread(chunk, 1, (size_t)chunk_size, f)) > 0) {
            char chunk_hex[65];
            tether_sha256_hex(chunk, n, chunk_hex);
            size_t b64cap = ((n + 2) / 3) * 4 + 1;
            char *b64 = (char *)malloc(b64cap);
            if (!b64) { failed = 1; break; }
            b64_encode(chunk, n, b64);
            StrBuf args;
            sb_init(&args);
            sb_puts(&args, "{\"path\":");
            sb_put_json_string(&args, dest);
            sb_printf(&args, ",\"index\":%lld,\"sha256\":", index);
            sb_put_json_string(&args, chunk_hex);
            sb_puts(&args, ",\"data\":");
            sb_put_json_string(&args, b64);
            sb_putc(&args, '}');
            free(b64);
            char *text = tool_call(&reader, "transfer_chunk", args.buf);
            sb_free(&args);
            if (!text) { failed = 1; break; }
            free(text);
            index++;
        }
        if (failed) goto done;
    }

    /* transfer_finish: only a verified answer counts as done. */
    {
        StrBuf args;
        sb_init(&args);
        sb_puts(&args, "{\"path\":");
        sb_put_json_string(&args, dest);
        sb_putc(&args, '}');
        char *text = tool_call(&reader, "transfer_finish", args.buf);
        sb_free(&args);
        if (!text) goto done;
        printf("%s\n", text);
        if (strstr(text, "verified: yes") == NULL) {
            fprintf(stderr, "tether-put: transfer NOT verified by the server.\n");
            free(text);
            goto done;
        }
        free(text);
    }
    printf("tether-put: %lld bytes -> %s:%d %s (sha256 %s, verified)\n",
           size, host, port, dest, file_hex);
    rc = 0;

done:
    close(fd);
    fclose(f);
    free(chunk);
    return rc;
}
