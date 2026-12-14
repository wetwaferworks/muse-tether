#define _POSIX_C_SOURCE 200809L
/* mcp_shim.c - tether-mcp-shim: the standalone stdio MCP server
 * handed to MCP-capable drivers (docs/CHAT-SPAN.md section 5.6,
 * class mcp). It speaks MCP on its stdio (initialize, tools/list,
 * tools/call) and forwards each call to the running bridge over
 * the bench-local rendezvous: a Unix domain socket at
 * <data dir>/bridge-tools.sock. It holds no token, knows no
 * workstation address, and listens on nothing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../server/json.h"

static int bridge_connect(void) {
    const char *home = getenv("MUSE_TETHER_BRIDGE_HOME");
    char path[1024];
    if (home && *home) snprintf(path, sizeof path, "%s/bridge-tools.sock", home);
    else {
        const char *h = getenv("HOME");
        snprintf(path, sizeof path, "%s/.muse-tether-bridge/bridge-tools.sock", h ? h : ".");
    }
    const char *override = getenv("TETHER_BRIDGE_TOOLS_SOCK");
    if (override && *override) snprintf(path, sizeof path, "%s", override);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%.*s", 100, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void send_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n <= 0) return;
        off += (size_t)n;
    }
}

/* One rendezvous round trip: sends one NDJSON line, reads one
 * NDJSON reply line (malloc'd, caller frees). */
static char *bridge_roundtrip(const char *line) {
    int fd = bridge_connect();
    if (fd < 0) return NULL;
    send_all(fd, line, strlen(line));
    send_all(fd, "\n", 1);
    StrBuf sb;
    sb_init(&sb);
    char c;
    ssize_t n;
    while ((n = read(fd, &c, 1)) > 0) {
        if (c == '\n') break;
        sb_putc(&sb, c);
        if (sb.len > (size_t)8 * 1024 * 1024) break;
    }
    close(fd);
    return sb.buf;
}

static void emit_result(const Json *id, const char *result_json) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    if (!id) sb_puts(&sb, "null");
    else if (id->type == JSON_NUMBER) sb_printf(&sb, "%lld", (long long)id->number);
    else if (id->type == JSON_STRING) sb_put_json_string(&sb, id->string);
    else sb_puts(&sb, "null");
    sb_puts(&sb, ",\"result\":");
    sb_puts(&sb, result_json ? result_json : "{}");
    sb_putc(&sb, '}');
    if (sb.buf) { fwrite(sb.buf, 1, sb.len, stdout); fputc('\n', stdout); fflush(stdout); }
    sb_free(&sb);
}

static void emit_error(const Json *id, const char *message) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    if (!id) sb_puts(&sb, "null");
    else if (id->type == JSON_NUMBER) sb_printf(&sb, "%lld", (long long)id->number);
    else if (id->type == JSON_STRING) sb_put_json_string(&sb, id->string);
    else sb_puts(&sb, "null");
    sb_puts(&sb, ",\"error\":{\"code\":-32000,\"message\":");
    sb_put_json_string(&sb, message);
    sb_puts(&sb, "}}");
    if (sb.buf) { fwrite(sb.buf, 1, sb.len, stdout); fputc('\n', stdout); fflush(stdout); }
    sb_free(&sb);
}

int main(void) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, stdin)) >= 0) {
        char err[64];
        Json *j = json_parse(line, err, sizeof err);
        if (!j) continue;
        const char *method = json_get_string(j, "method", NULL);
        const Json *id = json_get(j, "id");
        if (!method) { json_free(j); continue; }
        if (!id) { json_free(j); continue; } /* notification */
        if (strcmp(method, "initialize") == 0) {
            const Json *params = json_get(j, "params");
            const char *proto = json_get_string(params, "protocolVersion", "2024-11-05");
            StrBuf r;
            sb_init(&r);
            sb_puts(&r, "{\"protocolVersion\":");
            sb_put_json_string(&r, proto);
            sb_puts(&r, ",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"tether-mcp-shim\",\"version\":\"0.1\"}}");
            emit_result(id, r.buf ? r.buf : "{}");
            sb_free(&r);
        } else if (strcmp(method, "tools/list") == 0) {
            char *resp = bridge_roundtrip("{\"type\":\"tools_list\"}");
            if (!resp) {
                emit_result(id, "{\"tools\":[]}");
            } else {
                char e2[64];
                Json *rj = json_parse(resp, e2, sizeof e2);
                const Json *tools = rj ? json_get(rj, "tools") : NULL;
                StrBuf r;
                sb_init(&r);
                sb_puts(&r, "{\"tools\":");
                if (tools) {
                    /* serialize via a tiny local pass: reuse the raw
                     * tools array by re-parsing is overkill; the
                     * bridge sends the array as a string field too. */
                    const char *raw = json_get_string(rj, "tools_json", NULL);
                    sb_puts(&r, raw ? raw : "[]");
                } else sb_puts(&r, "[]");
                sb_putc(&r, '}');
                emit_result(id, r.buf ? r.buf : "{\"tools\":[]}");
                sb_free(&r);
                if (rj) json_free(rj);
                free(resp);
            }
        } else if (strcmp(method, "tools/call") == 0) {
            const Json *params = json_get(j, "params");
            const char *name = json_get_string(params, "name", "");
            const Json *args = params ? json_get(params, "arguments") : NULL;
            StrBuf req;
            sb_init(&req);
            sb_puts(&req, "{\"type\":\"tools_call\",\"name\":");
            sb_put_json_string(&req, name);
            sb_puts(&req, ",\"arguments\":");
            if (args) {
                /* serialize arguments with the shim's own writer */
                extern char *shim_serialize(const Json *);
                char *s = shim_serialize(args);
                sb_puts(&req, s ? s : "{}");
                free(s);
            } else sb_puts(&req, "{}");
            sb_putc(&req, '}');
            char *resp = bridge_roundtrip(req.buf ? req.buf : "{}");
            sb_free(&req);
            if (!resp) {
                emit_result(id, "{\"content\":[{\"type\":\"text\",\"text\":\"tether-mcp-shim: the bridge is not reachable on this bench\"}],\"isError\":true}");
            } else {
                char e2[64];
                Json *rj = json_parse(resp, e2, sizeof e2);
                const char *text = rj ? json_get_string(rj, "text", "") : "";
                int is_error = 1;
                if (rj) {
                    const Json *ie = json_get(rj, "is_error");
                    is_error = ie && ie->type == JSON_BOOL && ie->boolean;
                }
                StrBuf r;
                sb_init(&r);
                sb_puts(&r, "{\"content\":[{\"type\":\"text\",\"text\":");
                sb_put_json_string(&r, text);
                sb_printf(&r, "}],\"isError\":%s}", is_error ? "true" : "false");
                emit_result(id, r.buf ? r.buf : "{}");
                sb_free(&r);
                if (rj) json_free(rj);
                free(resp);
            }
        } else if (strcmp(method, "ping") == 0) {
            emit_result(id, "{}");
        } else {
            emit_error(id, "method not found");
        }
        json_free(j);
    }
    free(line);
    return 0;
}

/* Minimal JSON serializer for argument passthrough. */
static void ser(StrBuf *sb, const Json *v) {
    if (!v) { sb_puts(sb, "null"); return; }
    switch (v->type) {
    case JSON_NULL: sb_puts(sb, "null"); break;
    case JSON_BOOL: sb_puts(sb, v->boolean ? "true" : "false"); break;
    case JSON_NUMBER:
        if (v->number == (double)(long long)v->number) sb_printf(sb, "%lld", (long long)v->number);
        else sb_printf(sb, "%.17g", v->number);
        break;
    case JSON_STRING: sb_put_json_string(sb, v->string ? v->string : ""); break;
    case JSON_ARRAY:
        sb_putc(sb, '[');
        for (size_t i = 0; i < v->count; i++) { if (i) sb_putc(sb, ','); ser(sb, v->items[i]); }
        sb_putc(sb, ']');
        break;
    case JSON_OBJECT:
        sb_putc(sb, '{');
        for (size_t i = 0; i < v->count; i++) {
            if (i) sb_putc(sb, ',');
            sb_put_json_string(sb, v->keys[i]);
            sb_putc(sb, ':');
            ser(sb, v->items[i]);
        }
        sb_putc(sb, '}');
        break;
    }
}

char *shim_serialize(const Json *v) {
    StrBuf sb;
    sb_init(&sb);
    ser(&sb, v);
    return sb.buf ? sb.buf : strdup("{}");
}
