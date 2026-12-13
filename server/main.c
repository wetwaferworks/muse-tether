/* main.c - Muse Tether server: an MCP server over stdio.
 *
 * The transport is newline-delimited JSON-RPC on stdin/stdout, the
 * standard MCP stdio transport, so a Muse client on the same machine
 * can drive it today. Tool dispatch lives behind tether_tool_call so a
 * tailnet HTTP listener can be added later behind the same dispatch
 * without touching the tools.
 *
 * The server never listens on any network interface in this build.
 * When the network transport lands, it binds the Tailscale interface
 * only: tailnet only, no public listener, no port forwarding.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "json.h"
#include "tools.h"

#define TETHER_SERVER_NAME "muse-tether"
#define TETHER_SERVER_VERSION "0.1.0"
#define TETHER_DEFAULT_PROTOCOL "2024-11-05"

static TetherConfig g_cfg;

/* Portable line reader (getline is not in MSVC's CRT). */
static char *read_line(FILE *in) {
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    int c;
    int any = 0;
    while ((c = fgetc(in)) != EOF) {
        any = 1;
        if (c == '\n') break;
        if (len + 2 > cap) {
            cap *= 2;
            char *next = (char *)realloc(buf, cap);
            if (!next) { free(buf); return NULL; }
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
    return buf;
}

static void send_response(StrBuf *resp) {
    if (!resp->buf) return;
    fputs(resp->buf, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

/* Serialize a JSON-RPC id value back out (string, number, or null). */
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

static void reply_result(const Json *id, const char *result_json) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_put_id(&sb, id);
    sb_puts(&sb, ",\"result\":");
    sb_puts(&sb, result_json);
    sb_putc(&sb, '}');
    send_response(&sb);
    sb_free(&sb);
}

static void reply_error(const Json *id, int code, const char *message) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_put_id(&sb, id);
    sb_printf(&sb, ",\"error\":{\"code\":%d,\"message\":", code);
    sb_put_json_string(&sb, message);
    sb_puts(&sb, "}}");
    send_response(&sb);
    sb_free(&sb);
}

static void handle_initialize(const Json *id, const Json *params) {
    const char *proto = json_get_string(params, "protocolVersion", TETHER_DEFAULT_PROTOCOL);
    StrBuf result;
    sb_init(&result);
    sb_puts(&result, "{\"protocolVersion\":");
    sb_put_json_string(&result, proto);
    sb_puts(&result, ",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":");
    sb_put_json_string(&result, TETHER_SERVER_NAME);
    sb_puts(&result, ",\"version\":");
    sb_put_json_string(&result, TETHER_SERVER_VERSION);
    sb_puts(&result, "}}");
    reply_result(id, result.buf);
    sb_free(&result);
}

static void handle_tools_call(const Json *id, const Json *params) {
    const char *name = json_get_string(params, "name", NULL);
    const Json *args = json_get(params, "arguments");
    if (!name) {
        reply_error(id, -32602, "tools/call requires a tool name");
        return;
    }
    StrBuf text;
    sb_init(&text);
    char summary[192];
    int rc = tether_tool_call(&g_cfg, name, args, &text, summary, sizeof summary);

    char result_summary[256];
    if (rc == -1) {
        tether_journal(&g_cfg, name, summary, "error: unknown tool");
        reply_error(id, -32602, "unknown tool");
        sb_free(&text);
        return;
    }
    tether_oneline(result_summary, sizeof result_summary,
                   text.buf ? text.buf : "", 200);
    tether_journal(&g_cfg, name, summary,
                   rc ? result_summary : result_summary);

    StrBuf result;
    sb_init(&result);
    sb_puts(&result, "{\"content\":[{\"type\":\"text\",\"text\":");
    sb_put_json_string(&result, text.buf ? text.buf : "");
    sb_printf(&result, "}],\"isError\":%s}", rc ? "true" : "false");
    reply_result(id, result.buf);
    sb_free(&result);
    sb_free(&text);
}

/* Returns 1 when the server should exit. */
static int handle_line(char *line) {
    char err[128];
    Json *req = json_parse(line, err, sizeof err);
    if (!req) {
        reply_error(NULL, -32700, err[0] ? err : "parse error");
        return 0;
    }
    const char *method = json_get_string(req, "method", NULL);
    const Json *id = json_get(req, "id");
    const Json *params = json_get(req, "params");
    int is_notification = (id == NULL);

    if (method && strcmp(method, "exit") == 0) {
        json_free(req);
        return 1;
    }
    if (is_notification) {
        /* notifications/initialized and friends need no reply. */
        json_free(req);
        return 0;
    }
    if (!method) {
        reply_error(id, -32600, "invalid request: no method");
        json_free(req);
        return 0;
    }
    if (strcmp(method, "initialize") == 0) {
        handle_initialize(id, params);
    } else if (strcmp(method, "ping") == 0) {
        reply_result(id, "{}");
    } else if (strcmp(method, "tools/list") == 0) {
        StrBuf result;
        sb_init(&result);
        sb_puts(&result, "{\"tools\":");
        sb_puts(&result, TETHER_TOOLS_JSON);
        sb_putc(&result, '}');
        reply_result(id, result.buf);
        sb_free(&result);
    } else if (strcmp(method, "tools/call") == 0) {
        handle_tools_call(id, params);
    } else {
        reply_error(id, -32601, "method not found");
    }
    json_free(req);
    return 0;
}

int main(void) {
    if (!tether_config_load(&g_cfg)) return 1;
    tether_journal(&g_cfg, "server", "start",
                   "muse-tether 0.1.0 stdio transport");
    char *line;
    while ((line = read_line(stdin)) != NULL) {
        if (tether_kill_switch_engaged(&g_cfg)) {
            tether_journal(&g_cfg, "server", "kill switch",
                           "tether.stop present; exiting");
            free(line);
            break;
        }
        int done = 0;
        if (line[0] != '\0') done = handle_line(line);
        free(line);
        if (done) break;
    }
    tether_journal(&g_cfg, "server", "stop", "stdio closed or exit requested");
    return 0;
}
