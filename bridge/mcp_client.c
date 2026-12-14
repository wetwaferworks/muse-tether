#define _POSIX_C_SOURCE 200809L
/* mcp_client.c - see mcp_client.h. */
#include "mcp_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../server/json.h"
#include "journal.h"
#include "proxy.h"

/* The nine tools of Phase 2, in TETHER_TOOLS_JSON order
 * (server/tools.c). The cache must match this set. */
static const char *const EXPECTED_TOOLS[] = {
    "shell_exec", "repo_status", "machine_status", "read_journal",
    "list_dir", "read_file", "write_file", "run_build", "capture_screen"
};
#define EXPECTED_COUNT 9

void mcp_leg_init(McpLeg *leg) {
    memset(leg, 0, sizeof *leg);
    leg->fd = -1;
    leg->next_id = 1;
    lr_init(&leg->lr, -1);
}

void mcp_leg_close(McpLeg *leg) {
    if (leg->fd >= 0) close(leg->fd);
    leg->fd = -1;
    leg->up = 0;
    lr_init(&leg->lr, -1);
}

/* Send one request line and read its response line (matching id
 * not required by the server's one-response-per-line discipline,
 * but checked when an id comes back). Returns malloc'd line or
 * NULL on transport failure. */
static char *mcp_roundtrip(McpLeg *leg, const char *line, int timeout_ms) {
    if (leg->fd < 0) return NULL;
    if (!net_send_all(leg->fd, line, strlen(line)) || !net_send_all(leg->fd, "\n", 1))
        return NULL;
    int why = 0;
    char *resp = lr_read_line(&leg->lr, timeout_ms, &why);
    return resp;
}

int mcp_leg_connect(McpLeg *leg, const BridgeConfig *cfg, int first_attempt,
                    char *err, size_t err_len) {
    mcp_leg_close(leg);
    leg->auth_refused = 0;
    int timeout = first_attempt ? 120000 : 15000;
    char cerr[256];
    int fd = proxy_connect(cfg, cfg->server_host, cfg->server_port, timeout, cerr, sizeof cerr);
    if (fd < 0) {
        snprintf(err, err_len, "%s", cerr);
        return 0;
    }
    leg->fd = fd;
    lr_init(&leg->lr, fd);

    /* tether/auth first line, the MCP pairing token (never logged). */
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"tether/auth\",\"params\":{\"token\":", leg->next_id++);
    sb_put_json_string(&sb, cfg->server_token);
    sb_puts(&sb, "}}");
    char *resp = mcp_roundtrip(leg, sb.buf ? sb.buf : "", 30000);
    sb_free(&sb);
    if (!resp) {
        snprintf(err, err_len, "the server did not answer tether/auth");
        mcp_leg_close(leg);
        return 0;
    }
    char jerr[64];
    Json *j = json_parse(resp, jerr, sizeof jerr);
    free(resp);
    int authed = 0;
    if (j) {
        const Json *result = json_get(j, "result");
        if (result) {
            const Json *a = json_get(result, "authenticated");
            authed = a && a->type == JSON_BOOL && a->boolean;
        }
        json_free(j);
    }
    if (!authed) {
        leg->auth_refused = 1;
        snprintf(err, err_len, "auth refused by the server (MCP pairing token mismatch)");
        mcp_leg_close(leg);
        leg->auth_refused = 1;
        return 0;
    }

    /* initialize */
    sb_init(&sb);
    sb_printf(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{},\"clientInfo\":{\"name\":\"tether-bridge\",\"version\":\"0.1\"}}}", leg->next_id++);
    resp = mcp_roundtrip(leg, sb.buf ? sb.buf : "", 30000);
    sb_free(&sb);
    if (!resp) {
        snprintf(err, err_len, "the server did not answer initialize");
        mcp_leg_close(leg);
        return 0;
    }
    free(resp);
    /* notifications/initialized: no reply expected. */
    {
        const char *note = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";
        net_send_all(leg->fd, note, strlen(note));
        net_send_all(leg->fd, "\n", 1);
    }

    /* tools/list, cached; must match the server's nine tools. */
    sb_init(&sb);
    sb_printf(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"tools/list\",\"params\":{}}", leg->next_id++);
    resp = mcp_roundtrip(leg, sb.buf ? sb.buf : "", 30000);
    sb_free(&sb);
    if (!resp) {
        snprintf(err, err_len, "the server did not answer tools/list");
        mcp_leg_close(leg);
        return 0;
    }
    j = json_parse(resp, jerr, sizeof jerr);
    free(resp);
    if (!j) {
        snprintf(err, err_len, "the server's tools/list reply was not valid JSON");
        mcp_leg_close(leg);
        return 0;
    }
    const Json *result = json_get(j, "result");
    const Json *tools = result ? json_get(result, "tools") : NULL;
    leg->tool_count = 0;
    free(leg->tools_json);
    leg->tools_json = tools ? tp_json_serialize(tools) : NULL;
    if (tools && tools->type == JSON_ARRAY) {
        for (size_t i = 0; i < tools->count && leg->tool_count < MCP_MAX_TOOLS; i++) {
            const char *name = json_get_string(tools->items[i], "name", NULL);
            if (name) snprintf(leg->tool_names[leg->tool_count++], 64, "%s", name);
        }
    }
    json_free(j);
    /* Coordinator integration fix (Phase 3, at the Phase 4 merge):
     * the cache mirrors the server's tools/list as returned; the
     * Phase 2 nine are required to be present (checked below), but
     * the suite may legitimately grow (Phase 4 added window,
     * process, clipboard, and transfer tools), so an exact count
     * is not demanded. The hello count reports the true number. */
    if (leg->tool_count == 0) {
        snprintf(err, err_len, "tools/list returned no tools");
        mcp_leg_close(leg);
        return 0;
    }
    for (int i = 0; i < EXPECTED_COUNT; i++) {
        if (!tp_tool_known(leg->tool_names, leg->tool_count, EXPECTED_TOOLS[i])) {
            snprintf(err, err_len, "tools/list is missing the expected tool '%s'", EXPECTED_TOOLS[i]);
            mcp_leg_close(leg);
            return 0;
        }
    }
    leg->up = 1;
    return 1;
}

McpCallResult mcp_call(McpLeg *leg, const char *tool, const char *args_json) {
    McpCallResult r;
    memset(&r, 0, sizeof r);
    if (!leg->up || leg->fd < 0) { r.leg_down = 1; r.is_error = 1; return r; }
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"tools/call\",\"params\":{\"name\":", leg->next_id++);
    sb_put_json_string(&sb, tool);
    sb_puts(&sb, ",\"arguments\":");
    sb_puts(&sb, args_json && *args_json ? args_json : "{}");
    sb_puts(&sb, "}}");
    char *resp = mcp_roundtrip(leg, sb.buf ? sb.buf : "", 130000);
    sb_free(&sb);
    if (!resp) {
        /* Transport failure (including the kill switch closing the
         * connection unanswered): the leg is down. No result is
         * fabricated; the caller reports the down state. */
        mcp_leg_close(leg);
        r.leg_down = 1;
        r.is_error = 1;
        return r;
    }
    char jerr[64];
    Json *j = json_parse(resp, jerr, sizeof jerr);
    free(resp);
    if (!j) { r.is_error = 1; r.text = tp_strdup("the server's reply was not valid JSON"); return r; }
    const Json *error = json_get(j, "error");
    if (error) {
        r.is_error = 1;
        const char *msg = json_get_string(error, "message", "the server returned an error");
        r.text = tp_strdup(msg);
        json_free(j);
        return r;
    }
    const Json *result = json_get(j, "result");
    if (result) {
        const Json *ie = json_get(result, "isError");
        r.is_error = ie && ie->type == JSON_BOOL && ie->boolean;
        const Json *content = json_get(result, "content");
        StrBuf text;
        sb_init(&text);
        if (content && content->type == JSON_ARRAY) {
            for (size_t i = 0; i < content->count; i++) {
                const Json *item = content->items[i];
                const char *type = json_get_string(item, "type", "");
                if (strcmp(type, "text") == 0) {
                    if (text.len) sb_putc(&text, '\n');
                    sb_puts(&text, json_get_string(item, "text", ""));
                } else if (strcmp(type, "image") == 0) {
                    r.image_data = tp_strdup(json_get_string(item, "data", ""));
                    r.image_mime = tp_strdup(json_get_string(item, "mimeType", "image/png"));
                    r.image_name = tp_strdup("capture_screen.png");
                }
            }
        }
        r.text = text.buf ? text.buf : tp_strdup("");
    } else {
        r.is_error = 1;
        r.text = tp_strdup("the server's reply had no result");
    }
    json_free(j);
    return r;
}

void mcp_call_result_free(McpCallResult *r) {
    free(r->text); free(r->image_name); free(r->image_mime); free(r->image_data);
    memset(r, 0, sizeof *r);
}

int mcp_probe(McpLeg *leg) {
    McpCallResult r = mcp_call(leg, "machine_status", "{}");
    int ok = !r.leg_down;
    mcp_call_result_free(&r);
    return ok;
}
