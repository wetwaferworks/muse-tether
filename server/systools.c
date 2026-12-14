/* systools.c - see systools.h and docs/OPENBOT-FEATURE-MAP.md
 * rows F-09 (window and process management) and F-10 (clipboard).
 *
 * Order of operations for every tool here, following the
 * filetools discipline: build the gate subject, check the gate,
 * then act. The gate is checked before any platform code runs, so
 * in ask-first mode an ungranted call is refused by the permission
 * model and never reaches the OS.
 *
 * Journaling is summary form only. Window titles and process
 * names are the summary the F-09 row calls for; clipboard content
 * is never placed in a summary, in result text, or anywhere the
 * dispatch journal can see it (clipboard_read returns its content
 * only through the content channel, which dispatch does not
 * journal; its text channel carries fact and size only).
 *
 * Windows: EnumWindows / toolhelp / process APIs / clipboard
 * APIs. Non-Windows (the bench): no desktop, so every tool
 * answers honestly unavailable after the gate. Nothing is
 * fabricated. */
#include "systools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

#define CLIP_CAP (1024 * 1024) /* clipboard text: 1 MiB, as read_file */

#ifdef _WIN32
typedef struct { StrBuf *out; int count; } TetherWinCtx;
typedef struct { DWORD pid; HWND hwnd; } TetherFocusCtx;
BOOL CALLBACK tether_list_windows_cb(HWND hwnd, LPARAM lp);
BOOL CALLBACK tether_focus_cb(HWND hwnd, LPARAM lp);
#endif

/* Run the generalized gate for a subject. On refusal the standard
 * permission text is in out and 0 is returned (filetools' shape). */
static int gate_or_explain(TetherConfig *cfg, const char *origin,
                           const char *subject, StrBuf *out) {
    if (tether_permission_check_from(cfg, origin, subject)) return 1;
    sb_printf(out,
              "Permission not granted. Muse Tether is in ask-first mode and no "
              "grant pattern in grants.txt matches this call's subject. The "
              "request has been recorded in permission-requests.log in the "
              "Muse Tether data directory. The machine's owner can allow it "
              "once from the app, or allow it forever by adding a matching "
              "pattern to grants.txt.\n"
              "Subject: %s", subject);
    return 0;
}

#ifndef _WIN32
static int unavailable(StrBuf *out, const char *tool) {
    sb_printf(out,
              "%s: unavailable on this machine (no Windows desktop "
              "session). This tool works against the Windows desktop "
              "on the workstation; this machine has none, and no "
              "result was fabricated.", tool);
    return 1;
}
#endif /* !_WIN32 */

/* ---------------- list_windows (F-09) ---------------- */

int tether_tool_list_windows(TetherConfig *cfg, const char *origin,
                             StrBuf *out, char *summary,
                             size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "list_windows");
    if (!gate_or_explain(cfg, origin, "list_windows", out)) return 1;
#ifndef _WIN32
    return unavailable(out, "list_windows");
#else
    TetherWinCtx ctx;
    ctx.out = out;
    ctx.count = 0;
    sb_puts(out, "windows:\n");
    EnumWindows(tether_list_windows_cb, (LPARAM)&ctx);
    if (ctx.count == 0)
        sb_puts(out, "(no titled visible windows)\n");
    sb_printf(out, "count: %d\n", ctx.count);
    return 0;
#endif
}

#ifdef _WIN32
BOOL CALLBACK tether_list_windows_cb(HWND hwnd, LPARAM lp) {
    TetherWinCtx *ctx = (TetherWinCtx *)lp;
    if (!IsWindowVisible(hwnd)) return TRUE;
    char title[512];
    int n = GetWindowTextA(hwnd, title, sizeof title);
    if (n <= 0) return TRUE;
    char cls[128];
    GetClassNameA(hwnd, cls, sizeof cls);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    /* Titles are journal-summary material (F-09), collapsed to
     * one line by the caller's oneline discipline downstream. */
    sb_printf(ctx->out, "hwnd: %llu\tpid: %lu\tclass: %s\ttitle: %s\n",
              (unsigned long long)(uintptr_t)hwnd,
              (unsigned long)pid, cls, title);
    ctx->count++;
    return TRUE;
}
#endif

/* ---------------- list_processes (F-09) ---------------- */

int tether_tool_list_processes(TetherConfig *cfg, const char *origin,
                               StrBuf *out, char *summary,
                               size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "list_processes");
    if (!gate_or_explain(cfg, origin, "list_processes", out)) return 1;
#ifndef _WIN32
    return unavailable(out, "list_processes");
#else
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        sb_puts(out, "list_processes: could not take a process snapshot.");
        return 1;
    }
    PROCESSENTRY32 pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    int count = 0;
    sb_puts(out, "processes:\n");
    if (Process32First(snap, &pe)) {
        do {
            sb_printf(out, "pid: %lu\tparent: %lu\tthreads: %lu\t%s\n",
                      (unsigned long)pe.th32ProcessID,
                      (unsigned long)pe.th32ParentProcessID,
                      (unsigned long)pe.cntThreads, pe.szExeFile);
            count++;
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    sb_printf(out, "count: %d\n", count);
    return 0;
#endif
}

/* ---------------- process_control (F-09) ---------------- */

/* Every action is its own gate subject:
 *   start -> "process_start <path>"
 *   focus -> "process_focus <pid>"
 *   stop  -> "process_stop <pid>"  (termination: its own class,
 *   never folded into a broader grant) */
int tether_tool_process_control(TetherConfig *cfg, const char *origin,
                                const Json *args, StrBuf *out,
                                char *summary, size_t summary_len) {
    const char *action = json_get_string(args, "action", NULL);
    if (!action || !*action) {
        sb_puts(out, "process_control: missing required argument 'action' "
                     "(one of: start, focus, stop).");
        return 1;
    }
    int is_start = strcmp(action, "start") == 0;
    int is_focus = strcmp(action, "focus") == 0;
    int is_stop = strcmp(action, "stop") == 0;
    if (!is_start && !is_focus && !is_stop) {
        sb_printf(out, "process_control: unknown action '%s' "
                       "(one of: start, focus, stop).", action);
        return 1;
    }

    char subject[1200];
    unsigned long pid = 0;
    const char *path = NULL;
    if (is_start) {
        path = json_get_string(args, "path", NULL);
        if (!path || !*path) {
            sb_puts(out, "process_control: action 'start' requires "
                         "argument 'path' (the program to start).");
            return 1;
        }
        snprintf(subject, sizeof subject, "process_start %s", path);
    } else {
        double pid_d = json_get_number(args, "pid", -1);
        if (pid_d < 1 || pid_d > 4294967295.0) {
            sb_printf(out, "process_control: action '%s' requires a "
                           "valid argument 'pid'.", action);
            return 1;
        }
        pid = (unsigned long)pid_d;
        snprintf(subject, sizeof subject, "process_%s %lu",
                 action, pid);
    }
    if (summary) tether_oneline(summary, summary_len, subject, 160);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

#ifndef _WIN32
    return unavailable(out, "process_control");
#else
    if (is_start) {
        /* Quote the path as the command line's program token. */
        char cmdline[TETHER_PATH_MAX + 4];
        if (snprintf(cmdline, sizeof cmdline, "\"%s\"", path)
                >= (int)sizeof cmdline) {
            sb_puts(out, "process_control: path too long.");
            return 1;
        }
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        memset(&pi, 0, sizeof pi);
        if (!CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, 0,
                            NULL, NULL, &si, &pi)) {
            sb_printf(out, "process_control: could not start '%s' "
                           "(Windows error %lu).",
                      path, (unsigned long)GetLastError());
            return 1;
        }
        sb_printf(out, "process_control: started '%s' as pid %lu.",
                  path, (unsigned long)pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 0;
    }
    if (is_focus) {
        /* Find a visible titled window owned by the pid and bring
         * it to the foreground. */
        TetherFocusCtx fc;
        fc.pid = (DWORD)pid;
        fc.hwnd = NULL;
        EnumWindows(tether_focus_cb, (LPARAM)&fc);
        if (!fc.hwnd) {
            sb_printf(out, "process_control: no visible window found "
                           "for pid %lu; nothing was focused.",
                      pid);
            return 1;
        }
        if (IsIconic(fc.hwnd)) ShowWindow(fc.hwnd, SW_RESTORE);
        BringWindowToTop(fc.hwnd);
        SetForegroundWindow(fc.hwnd);
        sb_printf(out, "process_control: focused the window of pid %lu.",
                  pid);
        return 0;
    }
    /* stop: termination, gated under process_stop above. */
    {
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
        if (!h) {
            sb_printf(out, "process_control: could not open pid %lu "
                           "for termination (Windows error %lu).",
                      pid, (unsigned long)GetLastError());
            return 1;
        }
        int ok = TerminateProcess(h, 1) != 0;
        unsigned long err = GetLastError();
        CloseHandle(h);
        if (!ok) {
            sb_printf(out, "process_control: termination of pid %lu "
                           "failed (Windows error %lu).", pid, err);
            return 1;
        }
        sb_printf(out, "process_control: terminated pid %lu.", pid);
        return 0;
    }
#endif
}

#ifdef _WIN32
BOOL CALLBACK tether_focus_cb(HWND hwnd, LPARAM lp) {
    TetherFocusCtx *fc = (TetherFocusCtx *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == fc->pid && IsWindowVisible(hwnd) &&
        GetWindowTextLengthA(hwnd) > 0) {
        fc->hwnd = hwnd;
        return FALSE; /* stop enumerating */
    }
    return TRUE;
}
#endif

/* ---------------- clipboard_read (F-10) ---------------- */

/* A clipboard read is a data access like a file read: gated,
 * journaled in summary form, and its content is never journaled.
 * The content travels only in content_out (the channel dispatch
 * does not journal); text_out and the summary carry fact + size. */
int tether_tool_clipboard_read(TetherConfig *cfg, const char *origin,
                               StrBuf *text_out, StrBuf *content_out,
                               char *summary, size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "clipboard_read");
    if (!gate_or_explain(cfg, origin, "clipboard_read", text_out))
        return 1;
#ifndef _WIN32
    (void)content_out;
    return unavailable(text_out, "clipboard_read");
#else
    if (!OpenClipboard(NULL)) {
        sb_puts(text_out, "clipboard_read: the clipboard could not "
                          "be opened (another program may hold it).");
        return 1;
    }
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (!data) {
        CloseClipboard();
        sb_puts(text_out, "clipboard_read: the clipboard holds no "
                          "text (text is the supported form; image "
                          "carriage rides the file transfer path).");
        return 1;
    }
    const wchar_t *wtext = (const wchar_t *)GlobalLock(data);
    if (!wtext) {
        CloseClipboard();
        sb_puts(text_out, "clipboard_read: the clipboard text could "
                          "not be locked.");
        return 1;
    }
    int wlen = WideCharToMultiByte(CP_UTF8, 0, wtext, -1, NULL, 0,
                                   NULL, NULL);
    if (wlen <= 0) {
        GlobalUnlock(data);
        CloseClipboard();
        sb_puts(text_out, "clipboard_read: the clipboard text could "
                          "not be converted to UTF-8.");
        return 1;
    }
    size_t nbytes = (size_t)wlen - 1; /* without the NUL */
    if (nbytes > CLIP_CAP) {
        GlobalUnlock(data);
        CloseClipboard();
        sb_printf(text_out, "clipboard_read: the clipboard holds %zu "
                            "bytes of text, over the 1 MiB cap. "
                            "Refusing rather than returning a "
                            "partial read.", nbytes);
        return 1;
    }
    char *utf8 = (char *)malloc(nbytes + 1);
    if (!utf8) {
        GlobalUnlock(data);
        CloseClipboard();
        sb_puts(text_out, "clipboard_read: out of memory.");
        return 1;
    }
    WideCharToMultiByte(CP_UTF8, 0, wtext, -1, utf8, wlen, NULL, NULL);
    GlobalUnlock(data);
    CloseClipboard();

    if (summary)
        snprintf(summary, summary_len, "clipboard_read (%zu bytes)",
                 nbytes);
    sb_printf(text_out, "clipboard_read: %zu bytes of text", nbytes);
    if (content_out) {
        sb_puts(content_out, "[{\"type\":\"text\",\"text\":");
        sb_put_json_string(content_out, utf8);
        sb_puts(content_out, "}]");
    }
    free(utf8);
    return 0;
#endif
}

/* ---------------- clipboard_write (F-10) ---------------- */

int tether_tool_clipboard_write(TetherConfig *cfg, const char *origin,
                                const Json *args, StrBuf *out,
                                char *summary, size_t summary_len) {
    const char *text = json_get_string(args, "text", NULL);
    if (!text) {
        sb_puts(out, "clipboard_write: missing required argument 'text'.");
        return 1;
    }
    size_t nbytes = strlen(text);
    char subject[64];
    snprintf(subject, sizeof subject, "clipboard_write (%zu bytes)",
             nbytes);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (nbytes > CLIP_CAP) {
        sb_printf(out, "clipboard_write: %zu bytes is over the 1 MiB "
                       "text cap. Refusing.", nbytes);
        return 1;
    }
#ifndef _WIN32
    return unavailable(out, "clipboard_write");
#else
    int wlen = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (wlen <= 0) {
        sb_puts(out, "clipboard_write: the text could not be "
                     "converted to UTF-16.");
        return 1;
    }
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE,
                              (size_t)wlen * sizeof(wchar_t));
    if (!mem) {
        sb_puts(out, "clipboard_write: out of memory.");
        return 1;
    }
    wchar_t *wtext = (wchar_t *)GlobalLock(mem);
    if (!wtext) {
        GlobalFree(mem);
        sb_puts(out, "clipboard_write: the clipboard buffer could "
                     "not be locked.");
        return 1;
    }
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wtext, wlen);
    GlobalUnlock(mem);
    if (!OpenClipboard(NULL)) {
        GlobalFree(mem);
        sb_puts(out, "clipboard_write: the clipboard could not be "
                     "opened (another program may hold it).");
        return 1;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, mem)) {
        CloseClipboard();
        GlobalFree(mem);
        sb_puts(out, "clipboard_write: placing the text on the "
                     "clipboard failed.");
        return 1;
    }
    /* Ownership of mem passed to the clipboard. */
    CloseClipboard();
    sb_printf(out, "clipboard_write: placed %zu bytes of text on "
                   "the clipboard.", nbytes);
    return 0;
#endif
}
