/* agent.c - see agent.h.
 *
 * Process discipline follows the app's established pattern
 * (tether.c): anonymous pipes, worker threads, heap payloads posted
 * to the notify window, the window never blocks on the child.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agent.h"
#include "config.h"

#define DEFAULT_MARKER "<<tether-turn-end>>"
#define DEFAULT_IDLE_MS 1500

typedef struct {
    HWND notify;
    PROCESS_INFORMATION pi;
    int have_process;
    HANDLE stdin_wr;          /* parent -> agent stdin */
    HANDLE stdout_thread;
    HANDLE stderr_thread;
    HANDLE waiter_thread;
    HANDLE monitor_thread;    /* session mode idle watcher */
    CRITICAL_SECTION cs;
    int cs_ready;
    volatile LONG running;    /* a turn is in flight */
    volatile LONG stopped;    /* agent_stop() ended this turn */
    volatile LONG shutting_down;
    volatile LONG process_dead;
    int session_mode;
    char marker[256];
    long idle_ms;
    int images_delivered;
    char *accum;              /* current turn's stdout, whole */
    size_t accum_len, accum_cap;
    ULONGLONG turn_started;   /* GetTickCount64 at turn start */
    ULONGLONG last_output;    /* last stdout line arrival */
    DWORD spawn_error;        /* CreateProcess error when spawn fails */
} Agent;

static Agent g;

static char *dup_str(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void accum_reset(void) {
    EnterCriticalSection(&g.cs);
    g.accum_len = 0;
    if (g.accum) g.accum[0] = '\0';
    LeaveCriticalSection(&g.cs);
}

static void accum_add_line(const char *line) {
    EnterCriticalSection(&g.cs);
    size_t add = strlen(line) + 1; /* line + '\n' */
    if (g.accum_len + add + 1 > g.accum_cap) {
        size_t cap = (g.accum_len + add + 1) * 2;
        char *next = (char *)realloc(g.accum, cap);
        if (next) { g.accum = next; g.accum_cap = cap; }
    }
    if (g.accum && g.accum_len + add + 1 <= g.accum_cap) {
        memcpy(g.accum + g.accum_len, line, add - 1);
        g.accum_len += add - 1;
        g.accum[g.accum_len++] = '\n';
        g.accum[g.accum_len] = '\0';
    }
    LeaveCriticalSection(&g.cs);
}

static void post_line(UINT msg, const char *line) {
    char *copy = dup_str(line);
    if (!copy) return;
    if (g.notify && !g.shutting_down)
        PostMessageW(g.notify, msg, 0, (LPARAM)copy);
    else
        free(copy);
}

/* Complete the current turn exactly once and post WM_AGENT_DONE.
 * exit_code is the process code, or -1 for a spawn failure (then
 * err_fmt describes it). */
static void finish_turn(int exit_code, int spawn_failed,
                        const char *err_text) {
    if (InterlockedExchange(&g.running, 0) == 0) return;
    MtAgentDone *done = (MtAgentDone *)calloc(1, sizeof *done);
    if (!done) return;
    done->exit_code = exit_code;
    done->stopped = (int)g.stopped;
    done->spawn_failed = spawn_failed;
    done->images_delivered = g.images_delivered;
    EnterCriticalSection(&g.cs);
    done->text = dup_str(g.accum ? g.accum : "");
    LeaveCriticalSection(&g.cs);
    if (err_text)
        snprintf(done->error, sizeof done->error, "%s", err_text);
    if (g.notify && !g.shutting_down)
        PostMessageW(g.notify, WM_AGENT_DONE, 0, (LPARAM)done);
    else {
        free(done->text);
        free(done);
    }
}

/* ---------- pipe readers ---------- */

static void handle_stdout_line(const char *line) {
    g.last_output = GetTickCount64();
    if (g.session_mode && g.running &&
        strcmp(line, g.marker) == 0) {
        finish_turn(0, 0, NULL);
        return;
    }
    if (!g.running) return; /* session chatter between turns: not a card */
    accum_add_line(line);
    post_line(WM_AGENT_LINE, line);
}

typedef struct {
    HANDLE read_end;
    int is_stdout;
} ReaderArgs;

static DWORD WINAPI reader_main(LPVOID param) {
    ReaderArgs *args = (ReaderArgs *)param;
    HANDLE rd = args->read_end;
    int is_stdout = args->is_stdout;
    free(args);
    char chunk[4096];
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
                    char *next = (char *)realloc(line, (len + 1) * 2);
                    if (!next) { free(line); line = NULL; len = cap = 0; break; }
                    line = next;
                    cap = (len + 1) * 2;
                }
                if (line) {
                    line[len] = '\0';
                    if (is_stdout) handle_stdout_line(line);
                    else if (g.running) post_line(WM_AGENT_ACTIVITY, line);
                }
                len = 0;
            } else {
                if (len + 2 > cap) {
                    size_t ncap = cap ? cap * 2 : 4096;
                    char *next = (char *)realloc(line, ncap);
                    if (!next) { free(line); line = NULL; len = cap = 0; break; }
                    line = next;
                    cap = ncap;
                }
                if (line) line[len++] = c;
            }
        }
    }
    if (line && len > 0) {
        if (len + 1 > cap) {
            char *next = (char *)realloc(line, len + 1);
            if (next) { line = next; cap = len + 1; }
        }
        if (line) {
            line[len] = '\0';
            if (is_stdout) handle_stdout_line(line);
            else if (g.running) post_line(WM_AGENT_ACTIVITY, line);
        }
    }
    free(line);
    CloseHandle(rd);
    return 0;
}

/* Session idle watcher: a turn also ends when the stream has been
 * quiet for agent_idle_ms (measured from the turn start until the
 * first line arrives). */
static DWORD WINAPI monitor_main(LPVOID param) {
    (void)param;
    while (!g.process_dead && !g.shutting_down) {
        Sleep(50);
        if (!g.running || !g.session_mode) continue;
        ULONGLONG base = g.last_output > g.turn_started
                             ? g.last_output : g.turn_started;
        if (GetTickCount64() - base >= (ULONGLONG)g.idle_ms)
            finish_turn(0, 0, NULL);
    }
    return 0;
}

/* Process waiter. Oneshot: process exit completes the turn.
 * Session: exit completes a turn in flight, else reports GONE. */
static DWORD WINAPI waiter_main(LPVOID param) {
    (void)param;
    WaitForSingleObject(g.pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(g.pi.hProcess, &code);
    InterlockedExchange(&g.process_dead, 1);
    /* Let the readers drain what the process wrote before dying. */
    if (g.stdout_thread) WaitForSingleObject(g.stdout_thread, 2000);
    if (g.stderr_thread) WaitForSingleObject(g.stderr_thread, 2000);
    int was_running = (int)g.running;
    if (was_running) {
        finish_turn(g.stopped ? (int)code : (int)code, 0, NULL);
    } else if (g.session_mode && !g.shutting_down && g.notify) {
        PostMessageW(g.notify, WM_AGENT_GONE, (WPARAM)code, 0);
    }
    if (g.stdin_wr) { CloseHandle(g.stdin_wr); g.stdin_wr = NULL; }
    CloseHandle(g.pi.hProcess);
    CloseHandle(g.pi.hThread);
    g.have_process = 0;
    return 0;
}

/* ---------- command line ---------- */

/* Split args_text on whitespace, honoring double quotes. Returns a
 * NULL-terminated array of heap strings (free with free_tokens). */
static char **tokenize(const char *args_text, int *count_out) {
    int cap = 8, n = 0;
    char **toks = (char **)calloc((size_t)cap, sizeof *toks);
    if (!toks) { *count_out = 0; return NULL; }
    const char *p = args_text ? args_text : "";
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char buf[4096];
        size_t len = 0;
        int quoted = 0;
        while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
            if (*p == '"') { quoted = !quoted; p++; continue; }
            if (len + 1 < sizeof buf) buf[len++] = *p;
            p++;
        }
        buf[len] = '\0';
        if (n + 2 > cap) {
            cap *= 2;
            char **next = (char **)realloc(toks, (size_t)cap * sizeof *toks);
            if (!next) break;
            toks = next;
        }
        toks[n++] = dup_str(buf);
    }
    toks[n] = NULL;
    *count_out = n;
    return toks;
}

static void free_tokens(char **toks) {
    if (!toks) return;
    for (int i = 0; toks[i]; i++) free(toks[i]);
    free(toks);
}

/* Append one argument to a wide command line, quoting when needed. */
static void cmdline_add(wchar_t *out, size_t out_len, const char *arg_utf8,
                        int *first) {
    wchar_t wide[4096];
    if (!MultiByteToWideChar(CP_UTF8, 0, arg_utf8, -1, wide, 4096))
        return;
    int quote = wcschr(wide, L' ') != NULL || wcschr(wide, L'\t') != NULL ||
                wcschr(wide, L'"') != NULL || wide[0] == L'\0';
    size_t used = wcslen(out);
    size_t room = out_len > used ? out_len - used : 0;
    if (!*first && room > 1) { wcscat_s(out, out_len, L" "); used++; room--; }
    *first = 0;
    if (quote && room > 1) { wcscat_s(out, out_len, L"\""); }
    /* Escape embedded quotes with a backslash: the standard
     * CreateProcess argument convention. */
    for (const wchar_t *p = wide; *p; p++) {
        if (*p == L'"' && wcslen(out) + 2 < out_len) wcscat_s(out, out_len, L"\\");
        if (wcslen(out) + 1 < out_len) {
            size_t l = wcslen(out);
            out[l] = *p;
            out[l + 1] = L'\0';
        }
    }
    if (quote && wcslen(out) + 1 < out_len) wcscat_s(out, out_len, L"\"");
}

/* ---------- spawn ---------- */

/* Spawn the configured process. Fills g.pi and the pipe handles and
 * starts the reader/waiter (and session monitor) threads. Returns 1
 * on success; on failure g.spawn_error carries the Windows error. */
static int spawn_process(const char *command, const char *args_text,
                         const char *message,
                         const char *const *image_paths, int image_count,
                         char **stdin_payload_out) {
    int ntok = 0;
    char **toks = tokenize(args_text, &ntok);
    int has_prompt = 0, has_images = 0;
    for (int i = 0; i < ntok; i++) {
        if (strcmp(toks[i], "{prompt}") == 0) has_prompt = 1;
        if (strcmp(toks[i], "{images}") == 0) has_images = 1;
    }
    g.images_delivered = AGENT_IMAGES_NONE;
    if (image_count > 0)
        g.images_delivered = has_images ? AGENT_IMAGES_ARGS
                                        : AGENT_IMAGES_STDIN;

    wchar_t *cmdline = (wchar_t *)calloc(16384, sizeof(wchar_t));
    if (!cmdline) { free_tokens(toks); return 0; }
    int first = 1;
    cmdline_add(cmdline, 16384, command, &first);
    for (int i = 0; i < ntok; i++) {
        if (strcmp(toks[i], "{prompt}") == 0) continue;
        if (strcmp(toks[i], "{images}") == 0) {
            for (int k = 0; k < image_count; k++) {
                cmdline_add(cmdline, 16384, "--image", &first);
                cmdline_add(cmdline, 16384, image_paths[k], &first);
            }
            continue;
        }
        cmdline_add(cmdline, 16384, toks[i], &first);
    }
    if (has_prompt) cmdline_add(cmdline, 16384, message, &first);
    free_tokens(toks);

    /* stdin payload: the message, plus the image listing when the
     * paths are not going on the command line. */
    {
        size_t cap = strlen(message) + 4096;
        for (int k = 0; k < image_count; k++)
            cap += strlen(image_paths[k]) + 8;
        char *payload = (char *)malloc(cap);
        if (!payload) { free(cmdline); return 0; }
        snprintf(payload, cap, "%s", message);
        if (image_count > 0 && !has_images) {
            size_t used = strlen(payload);
            used += (size_t)snprintf(payload + used, cap - used,
                                     "\n\n[attached images]\n");
            for (int k = 0; k < image_count && used < cap; k++)
                used += (size_t)snprintf(payload + used, cap - used,
                                         "- %s\n", image_paths[k]);
        }
        *stdin_payload_out = payload;
    }

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;
    HANDLE in_rd = NULL, in_wr = NULL, out_rd = NULL, out_wr = NULL;
    HANDLE err_rd = NULL, err_wr = NULL;
    if (!CreatePipe(&in_rd, &in_wr, &sa, 0) ||
        !CreatePipe(&out_rd, &out_wr, &sa, 0) ||
        !CreatePipe(&err_rd, &err_wr, &sa, 0)) {
        if (in_rd) CloseHandle(in_rd);
        if (in_wr) CloseHandle(in_wr);
        if (out_rd) CloseHandle(out_rd);
        if (out_wr) CloseHandle(out_wr);
        if (err_rd) CloseHandle(err_rd);
        if (err_wr) CloseHandle(err_wr);
        free(cmdline);
        free(*stdin_payload_out);
        *stdin_payload_out = NULL;
        g.spawn_error = GetLastError();
        return 0;
    }
    SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_rd;
    si.hStdOutput = out_wr;
    si.hStdError = err_wr;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    DWORD err = started ? 0 : GetLastError();
    CloseHandle(in_rd);
    CloseHandle(out_wr);
    CloseHandle(err_wr);
    free(cmdline);
    if (!started) {
        CloseHandle(in_wr);
        CloseHandle(out_rd);
        CloseHandle(err_rd);
        free(*stdin_payload_out);
        *stdin_payload_out = NULL;
        g.spawn_error = err;
        return 0;
    }
    g.pi = pi;
    g.have_process = 1;
    g.stdin_wr = in_wr;
    InterlockedExchange(&g.process_dead, 0);

    ReaderArgs *ra = (ReaderArgs *)malloc(sizeof *ra);
    if (ra) { ra->read_end = out_rd; ra->is_stdout = 1;
              g.stdout_thread = CreateThread(NULL, 0, reader_main, ra, 0, NULL); }
    ReaderArgs *re = (ReaderArgs *)malloc(sizeof *re);
    if (re) { re->read_end = err_rd; re->is_stdout = 0;
              g.stderr_thread = CreateThread(NULL, 0, reader_main, re, 0, NULL); }
    g.waiter_thread = CreateThread(NULL, 0, waiter_main, NULL, 0, NULL);
    if (g.session_mode)
        g.monitor_thread = CreateThread(NULL, 0, monitor_main, NULL, 0, NULL);
    return 1;
}

static void write_stdin(const char *payload, int close_after) {
    if (!g.stdin_wr || !payload) return;
    const char *p = payload;
    size_t n = strlen(payload);
    while (n > 0) {
        DWORD w = 0;
        if (!WriteFile(g.stdin_wr, p, (DWORD)n, &w, NULL)) break;
        p += w;
        n -= (size_t)w;
    }
    if (close_after) {
        CloseHandle(g.stdin_wr);
        g.stdin_wr = NULL;
    }
}

/* ---------- public API ---------- */

int agent_is_configured(void) {
    char command[1024];
    return mt_config_get("agent_command", command, sizeof command);
}

void agent_not_configured_text(char *out, size_t out_len) {
    snprintf(out, out_len,
             "No agent is configured, so that message was not sent "
             "anywhere. Set agent_command in Settings (the local "
             "agent program this window talks to), then send again.");
}

int agent_start(HWND notify, const char *message_utf8,
                const char *const *image_paths, int image_count) {
    if (!message_utf8 || !*message_utf8) return AGENT_BAD_ARGS;
    if (InterlockedExchange(&g.running, 1) != 0) return AGENT_BUSY;
    if (!g.cs_ready) {
        InitializeCriticalSection(&g.cs);
        g.cs_ready = 1;
    }
    g.notify = notify;
    InterlockedExchange(&g.stopped, 0);
    InterlockedExchange(&g.shutting_down, 0);

    char command[1024], args_text[2048], mode[32];
    if (!mt_config_get("agent_command", command, sizeof command)) {
        InterlockedExchange(&g.running, 0);
        return AGENT_NOT_CONFIGURED;
    }
    if (!mt_config_get("agent_args", args_text, sizeof args_text))
        args_text[0] = '\0';
    if (!mt_config_get("agent_mode", mode, sizeof mode))
        snprintf(mode, sizeof mode, "%s", "oneshot");
    g.session_mode = strcmp(mode, "session") == 0;
    if (!mt_config_get("agent_turn_marker", g.marker, sizeof g.marker))
        snprintf(g.marker, sizeof g.marker, "%s", DEFAULT_MARKER);
    g.idle_ms = mt_config_get_long("agent_idle_ms", DEFAULT_IDLE_MS);
    if (g.idle_ms <= 0) g.idle_ms = DEFAULT_IDLE_MS;

    accum_reset();
    g.turn_started = GetTickCount64();
    g.last_output = 0;

    if (g.session_mode && g.have_process && !g.process_dead) {
        /* Reuse the long-lived process: message + newline only.
         * Images on a reused session process go by the stdin
         * listing; --image arguments exist only at spawn. */
        g.images_delivered = (image_count > 0) ? AGENT_IMAGES_STDIN
                                               : AGENT_IMAGES_NONE;
        size_t cap = strlen(message_utf8) + 4096;
        for (int k = 0; k < image_count; k++)
            cap += strlen(image_paths[k]) + 8;
        char *payload = (char *)malloc(cap);
        if (!payload) { InterlockedExchange(&g.running, 0); return AGENT_BAD_ARGS; }
        snprintf(payload, cap, "%s", message_utf8);
        if (image_count > 0) {
            size_t used = strlen(payload);
            used += (size_t)snprintf(payload + used, cap - used,
                                     "\n[attached images]\n");
            for (int k = 0; k < image_count && used < cap; k++)
                used += (size_t)snprintf(payload + used, cap - used,
                                         "- %s\n", image_paths[k]);
        }
        size_t used = strlen(payload);
        if (used + 2 < cap) { payload[used] = '\n'; payload[used + 1] = '\0'; }
        write_stdin(payload, 0);
        free(payload);
        return AGENT_OK;
    }

    char *payload = NULL;
    if (!spawn_process(command, args_text, message_utf8,
                       image_paths, image_count, &payload)) {
        char err[512];
        snprintf(err, sizeof err,
                 "The agent process could not be started (Windows "
                 "error %lu). Check agent_command in Settings.",
                 (unsigned long)g.spawn_error);
        /* running is still 1, so finish_turn posts the DONE. */
        finish_turn(-1, 1, err);
        return AGENT_OK;
    }
    if (g.session_mode) {
        size_t used = strlen(payload);
        char *with_nl = (char *)malloc(used + 2);
        if (with_nl) {
            memcpy(with_nl, payload, used);
            with_nl[used] = '\n';
            with_nl[used + 1] = '\0';
            write_stdin(with_nl, 0);
            free(with_nl);
        } else {
            write_stdin(payload, 0);
        }
        free(payload);
    } else {
        write_stdin(payload, 1);
        free(payload);
    }
    return AGENT_OK;
}

void agent_stop(void) {
    if (!g.running) return; /* Stop kills only the in-flight turn. */
    InterlockedExchange(&g.stopped, 1);
    if (g.have_process)
        TerminateProcess(g.pi.hProcess, 1);
    /* The waiter completes the turn (stopped = 1, partial text
     * kept). In session mode the process is gone too; the next
     * agent_start respawns it. */
}

int agent_is_running(void) {
    return (int)g.running;
}

void agent_shutdown(void) {
    InterlockedExchange(&g.shutting_down, 1);
    InterlockedExchange(&g.stopped, 1);
    if (g.have_process)
        TerminateProcess(g.pi.hProcess, 1);
    if (g.waiter_thread) {
        WaitForSingleObject(g.waiter_thread, 1500);
        CloseHandle(g.waiter_thread);
        g.waiter_thread = NULL;
    }
    if (g.stdout_thread) { CloseHandle(g.stdout_thread); g.stdout_thread = NULL; }
    if (g.stderr_thread) { CloseHandle(g.stderr_thread); g.stderr_thread = NULL; }
    if (g.monitor_thread) { CloseHandle(g.monitor_thread); g.monitor_thread = NULL; }
    free(g.accum);
    g.accum = NULL;
    g.accum_len = g.accum_cap = 0;
}
