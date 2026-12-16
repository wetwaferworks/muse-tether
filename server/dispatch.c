/* dispatch.c - see dispatch.h. This is the Phase 1 main.c request
 * machinery, moved behind an emit callback and an origin tag. The
 * stdio behavior is unchanged; the tailnet listener drives the same
 * code with origin "tailnet". */
#include "dispatch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "tools.h"
#include "transfer.h"
#include "input.h"
#include "browser.h"
#include "filetools.h"
#include "telemetry.h"
#include "console.h"
#include "tasks.h"

#define TETHER_SERVER_NAME "muse-tether"
#define TETHER_SERVER_VERSION "0.2.0"
#define TETHER_DEFAULT_PROTOCOL "2024-11-05"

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

static void reply_result(TetherEmitFn emit, void *ctx,
                         const Json *id, const char *result_json) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_put_id(&sb, id);
    sb_puts(&sb, ",\"result\":");
    sb_puts(&sb, result_json);
    sb_putc(&sb, '}');
    if (sb.buf) emit(ctx, sb.buf);
    sb_free(&sb);
}

static void reply_error(TetherEmitFn emit, void *ctx,
                        const Json *id, int code, const char *message) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_put_id(&sb, id);
    sb_printf(&sb, ",\"error\":{\"code\":%d,\"message\":", code);
    sb_put_json_string(&sb, message);
    sb_puts(&sb, "}}");
    if (sb.buf) emit(ctx, sb.buf);
    sb_free(&sb);
}

static void handle_initialize(TetherEmitFn emit, void *ctx,
                              const Json *id, const Json *params) {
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
    reply_result(emit, ctx, id, result.buf);
    sb_free(&result);
}

static void handle_tools_call(TetherConfig *cfg, const char *origin,
                              TetherEmitFn emit, void *ctx,
                              const Json *id, const Json *params) {
    const char *name = json_get_string(params, "name", NULL);
    const Json *args = json_get(params, "arguments");
    if (!name) {
        reply_error(emit, ctx, id, -32602, "tools/call requires a tool name");
        return;
    }
    StrBuf text;
    sb_init(&text);
    StrBuf content;
    sb_init(&content);
    char summary[192];
    char tool_result_summary[256];
    int rc = tether_tool_call(cfg, origin, name, args, &text, &content,
                              summary, sizeof summary,
                              tool_result_summary,
                              sizeof tool_result_summary);

    /* Journal args summary: non-stdio origins are prefixed so the
     * journal always shows where a call came from. */
    char journal_args[256];
    if (origin && strcmp(origin, "stdio") != 0)
        snprintf(journal_args, sizeof journal_args, "[%s] %s",
                 origin, summary);
    else
        snprintf(journal_args, sizeof journal_args, "%s", summary);

    if (rc == -1) {
        tether_journal(cfg, name, journal_args, "error: unknown tool");
        reply_error(emit, ctx, id, -32602, "unknown tool");
        sb_free(&text);
        sb_free(&content);
        return;
    }
    /* Journal ONLY the result summary the tool layer supplied
     * (tools.h). Result text is never journaled generically: a
     * content-bearing result (read_file's file content was the
     * proven case, code review 2026-12-13, Finding 1) is recorded
     * as fact and size by the tool layer, and a tool that supplies
     * no summary is recorded as a bare byte count. */
    char result_summary[256];
    if (tool_result_summary[0]) {
        tether_oneline(result_summary, sizeof result_summary,
                       tool_result_summary, 200);
    } else {
        snprintf(result_summary, sizeof result_summary,
                 "result: %zu bytes (not journaled)", text.len);
    }
    tether_journal(cfg, name, journal_args, result_summary);

    StrBuf result;
    sb_init(&result);
    if (content.len > 0) {
        /* The tool supplied its own content array (e.g. an image). */
        sb_puts(&result, "{\"content\":");
        sb_puts(&result, content.buf);
    } else {
        sb_puts(&result, "{\"content\":[{\"type\":\"text\",\"text\":");
        sb_put_json_string(&result, text.buf ? text.buf : "");
        sb_puts(&result, "}]");
    }
    sb_printf(&result, ",\"isError\":%s}", rc ? "true" : "false");
    reply_result(emit, ctx, id, result.buf);
    sb_free(&result);
    sb_free(&text);
    sb_free(&content);
}

int tether_dispatch_line(TetherConfig *cfg, const char *origin,
                         const char *line, TetherEmitFn emit,
                         void *emit_ctx) {
    if (tether_kill_switch_engaged(cfg)) {
        tether_console_stop_all();
        tether_journal(cfg, "server", "kill switch",
                       "tether.stop present; closing connection");
        return 1;
    }
    char err[128];
    Json *req = json_parse(line, err, sizeof err);
    if (!req) {
        reply_error(emit, emit_ctx, NULL, -32700, err[0] ? err : "parse error");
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
        reply_error(emit, emit_ctx, id, -32600, "invalid request: no method");
        json_free(req);
        return 0;
    }
    if (strcmp(method, "initialize") == 0) {
        handle_initialize(emit, emit_ctx, id, params);
    } else if (strcmp(method, "ping") == 0) {
        reply_result(emit, emit_ctx, id, "{}");
    } else if (strcmp(method, "tools/list") == 0) {
        StrBuf result;
        sb_init(&result);
        sb_puts(&result, "{\"tools\":");
        /* The served list is TETHER_TOOLS_JSON with the Phase 4
         * F-06 transfer fragment (TETHER_TRANSFER_TOOLS_JSON, its
         * own array of five) spliced in before the closing
         * bracket, so the transfer tools register from transfer.c
         * without tools.c carrying a second copy of their JSON. */
        {
            size_t n = strlen(TETHER_TOOLS_JSON);
            if (n && TETHER_TOOLS_JSON[n - 1] == ']') n--;
            sb_putn(&result, TETHER_TOOLS_JSON, n);
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_TRANSFER_TOOLS_JSON + 1);
            /* Phase 4 F-01: splice the input fragment the same
             * way. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_INPUT_TOOLS_JSON + 1);
            /* Phase 4 F-11: splice the browser fragment the
             * same way. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_BROWSER_TOOLS_JSON + 1);
            /* Operator's Toolkit (Scout): splice the
             * file-senses fragment the same way. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_FILE_TOOLS_JSON + 1);
            /* Operator's Toolkit (telemetry area): splice
             * the telemetry fragment the same way. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_TELEMETRY_TOOLS_JSON + 1);
            /* Operator's Toolkit: splice the console fragment
             * the same way. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_CONSOLE_TOOLS_JSON + 1);
            /* Task system: the tasks fragment ends the served
             * array. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_TASKS_TOOLS_JSON + 1);
        }
        sb_putc(&result, '}');
        reply_result(emit, emit_ctx, id, result.buf);
        sb_free(&result);
    } else if (strcmp(method, "tools/call") == 0) {
        handle_tools_call(cfg, origin, emit, emit_ctx, id, params);
    } else {
        reply_error(emit, emit_ctx, id, -32601, "method not found");
    }
    json_free(req);
    return 0;
}
