/* tether.c - the app side of the Muse Tether wire. See tether.h.
 *
 * One child process (tether-server.exe beside the app), two
 * anonymous pipes, newline-delimited JSON-RPC: the same MCP stdio
 * protocol the server's smoke test proves. A reader thread owns the
 * child's stdout and hands each response line to whichever request
 * is waiting; requests are strictly one at a time, which matches
 * the protocol's request/response rhythm on a single pipe.
 *
 * Parsing and building use the server's own JSON code (server/
 * json.c, linked into the app): one implementation of the wire
 * format, shared by both ends.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/json.h"
#include "tether.h"

typedef struct {
    HWND notify;
    unsigned generation;
    PROCESS_INFORMATION pi;
    int have_process;
    HANDLE write_end; /* parent -> child stdin */
    HANDLE read_end;  /* parent <- child stdout */
    HANDLE reader;
    CRITICAL_SECTION cs;
    HANDLE resp_event; /* set when resp_line is delivered or EOF hits */
    char *resp_line;   /* mailbox: one response line, owned by taker */
    int resp_eof;
    volatile LONG stop;
    volatile LONG busy;
    volatile LONG connected;
    long next_id;
    int cs_ready;
} Client;

static Client g;

static char *dup_str(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* ---------- reader thread ---------- */

static DWORD WINAPI reader_main(LPVOID param) {
    HANDLE rd = (HANDLE)param;
    char chunk[8192];
    char *line = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(rd, chunk, sizeof chunk, &n, NULL) || n == 0) break;
        for (DWORD i = 0; i < n; i++) {
            char c = chunk[i];
            if (c == '\n') {
                if (len && line[len - 1] == '\r') len--;
                if (len + 1 > cap) {
                    cap = (len + 1) * 2;
                    char *next = (char *)realloc(line, cap);
                    if (!next) { free(line); line = NULL; len = cap = 0; break; }
                    line = next;
                }
                if (line) line[len] = '\0';
                EnterCriticalSection(&g.cs);
                free(g.resp_line);
                g.resp_line = line;
                SetEvent(g.resp_event);
                LeaveCriticalSection(&g.cs);
                line = NULL;
                len = cap = 0;
            } else {
                if (len + 2 > cap) {
                    cap = cap ? cap * 2 : 4096;
                    char *next = (char *)realloc(line, cap);
                    if (!next) { free(line); line = NULL; len = cap = 0; break; }
                    line = next;
                }
                if (line) line[len++] = c;
            }
        }
    }
    free(line);
    /* The pipe closed: complete any pending request with EOF and, if
     * this was a live connection the user did not close on purpose,
     * tell the window the server is gone. */
    EnterCriticalSection(&g.cs);
    g.resp_eof = 1;
    SetEvent(g.resp_event);
    int was_connected = (int)g.connected;
    unsigned gen = g.generation;
    LeaveCriticalSection(&g.cs);
    if (was_connected && !g.stop) {
        InterlockedExchange(&g.connected, 0);
        if (g.notify) PostMessageW(g.notify, WM_TETHER_GONE, (WPARAM)gen, 0);
    }
    return 0;
}

/* ---------- request/response ---------- */

static int write_line(const char *line) {
    size_t n = strlen(line);
    const char *p = line;
    while (n > 0) {
        DWORD w = 0;
        if (!WriteFile(g.write_end, p, (DWORD)n, &w, NULL)) return 0;
        p += w;
        n -= w;
    }
    DWORD w = 0;
    return WriteFile(g.write_end, "\n", 1, &w, NULL) != 0;
}

/* Send one JSON line and wait for the single response line. Returns
 * a malloc'd line, or NULL on timeout, EOF, or write failure. */
static char *request(const char *line, DWORD timeout_ms) {
    EnterCriticalSection(&g.cs);
    free(g.resp_line);
    g.resp_line = NULL;
    g.resp_eof = 0;
    ResetEvent(g.resp_event);
    LeaveCriticalSection(&g.cs);
    if (!write_line(line)) return NULL;
    if (WaitForSingleObject(g.resp_event, timeout_ms) != WAIT_OBJECT_0)
        return NULL;
    EnterCriticalSection(&g.cs);
    char *r = g.resp_line;
    g.resp_line = NULL;
    LeaveCriticalSection(&g.cs);
    return r;
}

static void teardown(void) {
    InterlockedExchange(&g.stop, 1);
    InterlockedExchange(&g.connected, 0);
    if (g.write_end) {
        /* Closing the child's stdin is its clean shutdown signal:
         * the server exits when its stdio closes. */
        CloseHandle(g.write_end);
        g.write_end = NULL;
    }
    if (g.have_process) {
        if (WaitForSingleObject(g.pi.hProcess, 800) == WAIT_TIMEOUT)
            TerminateProcess(g.pi.hProcess, 0);
        CloseHandle(g.pi.hProcess);
        CloseHandle(g.pi.hThread);
        g.have_process = 0;
    }
    if (g.read_end) {
        CloseHandle(g.read_end);
        g.read_end = NULL;
    }
    if (g.reader) {
        WaitForSingleObject(g.reader, 1000);
        CloseHandle(g.reader);
        g.reader = NULL;
    }
    EnterCriticalSection(&g.cs);
    free(g.resp_line);
    g.resp_line = NULL;
    LeaveCriticalSection(&g.cs);
}

/* ---------- connect ---------- */

static void post_info(TetherInfo *info) {
    if (g.notify) PostMessageW(g.notify, WM_TETHER_CONNECTED, 0, (LPARAM)info);
    else free(info);
}

static void fail_info(TetherInfo *info, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    snprintf(info->error, sizeof info->error, "%s", buf);
    info->ok = 0;
    teardown();
    post_info(info);
}

static DWORD WINAPI connect_main(LPVOID param) {
    unsigned gen = (unsigned)(uintptr_t)param;
    TetherInfo *info = (TetherInfo *)calloc(1, sizeof *info);
    if (!info) return 0;
    info->generation = gen;

    /* tether-server.exe lives beside the app executable. */
    wchar_t exe_path[1024];
    DWORD pn = GetModuleFileNameW(NULL, exe_path, 1024);
    if (pn == 0 || pn >= 1024) {
        fail_info(info, "The app could not find its own location, so it "
                        "cannot look for tether-server.exe.");
        return 0;
    }
    wchar_t *slash = wcsrchr(exe_path, L'\\');
    if (slash) slash[1] = L'\0';
    wchar_t server_path[1100];
    _snwprintf(server_path, 1100, L"%stether-server.exe", exe_path);
    server_path[1099] = L'\0';

    if (GetFileAttributesW(server_path) == INVALID_FILE_ATTRIBUTES) {
        fail_info(info, "tether-server.exe was not found next to "
                        "muse-tether-app.exe. The two programs are built "
                        "side by side: run build.bat in the Muse Tether "
                        "folder, then press Connect again.");
        return 0;
    }

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;
    HANDLE stdin_rd = NULL, stdin_wr = NULL, stdout_rd = NULL, stdout_wr = NULL;
    if (!CreatePipe(&stdin_rd, &stdin_wr, &sa, 0) ||
        !CreatePipe(&stdout_rd, &stdout_wr, &sa, 0)) {
        if (stdin_rd) CloseHandle(stdin_rd);
        if (stdin_wr) CloseHandle(stdin_wr);
        if (stdout_rd) CloseHandle(stdout_rd);
        if (stdout_wr) CloseHandle(stdout_wr);
        fail_info(info, "Windows could not create the pipes the tether "
                        "talks over. Press Connect to try again.");
        return 0;
    }
    SetHandleInformation(stdin_wr, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdout_rd, HANDLE_FLAG_INHERIT, 0);
    /* The server's stderr has nowhere useful to go in the app; the
     * server journals its own errors to its file. Send it to NUL so
     * nothing stray can corrupt the JSON-RPC stream. */
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, 0, NULL);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_rd;
    si.hStdOutput = stdout_wr;
    si.hStdError = nul ? nul : stdout_wr;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(server_path, NULL, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(stdin_rd);
    CloseHandle(stdout_wr);
    if (nul) CloseHandle(nul);
    if (!started) {
        DWORD err = GetLastError();
        CloseHandle(stdin_wr);
        CloseHandle(stdout_rd);
        fail_info(info, "Windows could not start tether-server.exe "
                        "(error %lu). Check that the file is not blocked, "
                        "then press Connect again.", (unsigned long)err);
        return 0;
    }
    g.pi = pi;
    g.have_process = 1;
    g.write_end = stdin_wr;
    g.read_end = stdout_rd;
    g.reader = CreateThread(NULL, 0, reader_main, (LPVOID)stdout_rd, 0, NULL);

    /* The MCP handshake, then the tool list. */
    char *resp = request("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                         "\"params\":{\"protocolVersion\":\"2024-11-05\","
                         "\"capabilities\":{},\"clientInfo\":{\"name\":"
                         "\"muse-tether-app\",\"version\":\"1.1\"}}}",
                         10000);
    if (!resp) {
        fail_info(info, "tether-server.exe started but did not answer the "
                        "opening handshake, so it was stopped. Press "
                        "Connect to try again.");
        return 0;
    }
    char perr[128];
    Json *root = json_parse(resp, perr, sizeof perr);
    free(resp);
    if (!root) {
        fail_info(info, "The tether server answered the handshake with "
                        "something unreadable, so it was stopped.");
        return 0;
    }
    const Json *error = json_get(root, "error");
    if (error) {
        const char *msg = json_get_string(error, "message", "unknown error");
        char mbuf[256];
        snprintf(mbuf, sizeof mbuf, "%s", msg);
        json_free(root);
        fail_info(info, "The tether server refused the handshake: %s", mbuf);
        return 0;
    }
    const Json *result = json_get(root, "result");
    const Json *server_info = result ? json_get(result, "serverInfo") : NULL;
    snprintf(info->server_name, sizeof info->server_name, "%s",
             json_get_string(server_info, "name", "muse-tether"));
    snprintf(info->server_version, sizeof info->server_version, "%s",
             json_get_string(server_info, "version", "?"));
    json_free(root);

    write_line("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");

    resp = request("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}",
                   10000);
    if (!resp) {
        fail_info(info, "The tether server answered the handshake but not "
                        "the tool list request, so it was stopped. Press "
                        "Connect to try again.");
        return 0;
    }
    root = json_parse(resp, perr, sizeof perr);
    free(resp);
    if (!root) {
        fail_info(info, "The tether server's tool list was unreadable, so "
                        "it was stopped.");
        return 0;
    }
    result = json_get(root, "result");
    const Json *tools = result ? json_get(result, "tools") : NULL;
    if (tools && tools->type == JSON_ARRAY) {
        for (size_t i = 0; i < tools->count && info->tool_count < TETHER_MAX_TOOLS; i++) {
            const char *name = json_get_string(tools->items[i], "name", NULL);
            if (name) {
                snprintf(info->tools[info->tool_count],
                         TETHER_TOOL_NAME_MAX, "%s", name);
                info->tool_count++;
            }
        }
    }
    json_free(root);
    if (info->tool_count == 0) {
        fail_info(info, "The tether server reported no tools, so it was "
                        "stopped. Press Connect to try again.");
        return 0;
    }

    info->ok = 1;
    InterlockedExchange(&g.connected, 1);
    post_info(info);
    return 0;
}

unsigned tether_start(HWND notify) {
    if (!g.cs_ready) {
        InitializeCriticalSection(&g.cs);
        g.resp_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        g.next_id = 100;
        g.cs_ready = 1;
    }
    teardown();
    InterlockedExchange(&g.stop, 0);
    InterlockedExchange(&g.busy, 0);
    g.notify = notify;
    g.generation++;
    HANDLE th = CreateThread(NULL, 0, connect_main,
                             (LPVOID)(uintptr_t)g.generation, 0, NULL);
    if (!th) return 0;
    CloseHandle(th);
    return g.generation;
}

void tether_disconnect(void) {
    g.generation++; /* stale results from this connection are ignored */
    teardown();
}

/* ---------- tool calls ---------- */

typedef struct {
    char tool[TETHER_TOOL_NAME_MAX];
    char *args_json;
    unsigned generation;
} CallReq;

static DWORD WINAPI call_main(LPVOID param) {
    CallReq *req = (CallReq *)param;
    TetherCallResult *res = (TetherCallResult *)calloc(1, sizeof *res);
    if (!res) {
        free(req->args_json);
        free(req);
        InterlockedExchange(&g.busy, 0);
        return 0;
    }
    res->generation = req->generation;
    snprintf(res->tool, sizeof res->tool, "%s", req->tool);

    StrBuf sb;
    sb_init(&sb);
    long id = InterlockedIncrement(&g.next_id);
    sb_printf(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"tools/call\","
                   "\"params\":{\"name\":", id);
    sb_put_json_string(&sb, req->tool);
    sb_puts(&sb, ",\"arguments\":");
    sb_puts(&sb, req->args_json ? req->args_json : "{}");
    sb_puts(&sb, "}}");
    /* The server's own shell timeout caps at 120 s; allow margin. */
    char *resp = request(sb.buf, 150000);
    sb_free(&sb);
    free(req->args_json);
    free(req);

    if (!resp) {
        res->is_error = 1;
        res->text = dup_str("the tether server did not answer this call. "
                            "It may have stopped; the status in the rail "
                            "shows the connection as it stands.");
    } else {
        char perr[128];
        Json *root = json_parse(resp, perr, sizeof perr);
        free(resp);
        if (!root) {
            res->is_error = 1;
            res->text = dup_str("the tether server answered with something "
                                "unreadable.");
        } else {
            const Json *error = json_get(root, "error");
            if (error) {
                const char *msg = json_get_string(error, "message",
                                                  "unknown error");
                StrBuf eb;
                sb_init(&eb);
                sb_printf(&eb, "the server answered with an error: %s", msg);
                res->is_error = 1;
                res->text = eb.buf; /* take ownership */
            } else {
                const Json *result = json_get(root, "result");
                const Json *content = result ? json_get(result, "content") : NULL;
                const char *text = "";
                if (content && content->type == JSON_ARRAY && content->count > 0)
                    text = json_get_string(content->items[0], "text", "");
                const Json *ie = result ? json_get(result, "isError") : NULL;
                res->is_error = (ie && ie->type == JSON_BOOL && ie->boolean) ? 1 : 0;
                res->text = dup_str(text);
            }
            json_free(root);
        }
    }
    if (g.notify) PostMessageW(g.notify, WM_TETHER_RESULT, 0, (LPARAM)res);
    else { free(res->text); free(res); }
    InterlockedExchange(&g.busy, 0);
    return 0;
}

int tether_call(const char *tool, const char *args_json) {
    if (!g.connected || !tool) return -1;
    if (InterlockedExchange(&g.busy, 1) != 0) return -1;
    CallReq *req = (CallReq *)calloc(1, sizeof *req);
    if (!req) {
        InterlockedExchange(&g.busy, 0);
        return -1;
    }
    snprintf(req->tool, sizeof req->tool, "%s", tool);
    req->args_json = dup_str(args_json ? args_json : "{}");
    req->generation = g.generation;
    HANDLE th = CreateThread(NULL, 0, call_main, req, 0, NULL);
    if (!th) {
        free(req->args_json);
        free(req);
        InterlockedExchange(&g.busy, 0);
        return -1;
    }
    CloseHandle(th);
    return 0;
}

int tether_call_shell(const char *command_utf8) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"command\":");
    sb_put_json_string(&sb, command_utf8 ? command_utf8 : "");
    sb_putc(&sb, '}');
    int rc = tether_call("shell_exec", sb.buf ? sb.buf : "{}");
    sb_free(&sb);
    return rc;
}

int tether_call_repo_status(const char *path_utf8) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"path\":");
    sb_put_json_string(&sb, path_utf8 ? path_utf8 : "");
    sb_putc(&sb, '}');
    int rc = tether_call("repo_status", sb.buf ? sb.buf : "{}");
    sb_free(&sb);
    return rc;
}
