/* update.c - self-update for developer installs. See update.h.
 *
 * The flow, all of it user-initiated from the Check for updates
 * button and reported step by step in the window:
 *
 *   1. Resolve the checkout (repo_dir in tether-app.conf; default:
 *      the folder this executable lives in, recorded on first use).
 *   2. git fetch; compare HEAD with origin/main.
 *   3. Up to date: say so and stop. Behind and fast-forwardable:
 *      git pull --ff-only. Anything else: stop, change nothing.
 *   4. Set the running executable aside (a running exe cannot be
 *      overwritten, but it can be renamed), run build.bat, and on
 *      success start the new binary and exit. On build failure the
 *      previous executable is put back and this one keeps running:
 *      the user is never left with nothing.
 *
 * Commands run through the server's own tether_run_shell (server/
 * core.c, linked into the app): the same process-spawning and
 * output-capture discipline, including the drain-after-exit fix.
 * Attempts and outcomes are journaled to app.journal in the data
 * directory as well as shown in the window.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/core.h"
#include "update.h"

static HWND g_notify;
static volatile LONG g_running;

/* ---------- small helpers ---------- */

static char *dup_str(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void data_path(char *out, size_t out_len, const char *name) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    snprintf(out, out_len, "%s\\%s", dir, name);
}

static void journal_line(const char *text) {
    char path[TETHER_PATH_MAX];
    data_path(path, sizeof path, "app.journal");
    FILE *f = fopen(path, "a");
    if (!f) return;
    char now[32];
    tether_now_utc(now, sizeof now);
    char one[1024];
    tether_oneline(one, sizeof one, text, sizeof one - 1);
    fprintf(f, "%s\tupdate\t%s\n", now, one);
    fclose(f);
}

/* Post one status line to the window and journal it. */
static void step(const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    journal_line(buf);
    if (g_notify) {
        char *copy = dup_str(buf);
        if (copy) {
            if (!PostMessageW(g_notify, WM_TETHER_UPDATE_STEP, 0, (LPARAM)copy))
                free(copy);
        }
    }
}

static void finish(int outcome) {
    InterlockedExchange(&g_running, 0);
    if (g_notify) PostMessageW(g_notify, WM_TETHER_UPDATE_DONE,
                               (WPARAM)outcome, 0);
}

/* Run one command line through the server's shell runner. Returns
 * the exit code (-1 spawn failure, -2 timeout). */
static int run(char *out, size_t out_len, int timeout_ms, const char *fmt, ...) {
    char cmd[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    int truncated = 0;
    return tether_run_shell(cmd, timeout_ms, out, out_len, &truncated);
}

static void first_line(const char *text, char *out, size_t out_len) {
    size_t i = 0;
    while (text && text[i] && text[i] != '\n' && text[i] != '\r' && i + 1 < out_len) {
        out[i] = text[i];
        i++;
    }
    out[i] = '\0';
}

static const char *tail_of(const char *text, size_t max_chars) {
    size_t n = strlen(text);
    if (n <= max_chars) return text;
    return text + (n - max_chars);
}

/* ---------- checkout resolution ---------- */

/* Read repo_dir from tether-app.conf. Returns 1 when recorded. */
static int read_repo_dir(char *out, size_t out_len) {
    char path[TETHER_PATH_MAX];
    data_path(path, sizeof path, "tether-app.conf");
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[UPDATE_REPO_DIR_MAX + 64];
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "repo_dir=", 9) == 0) {
            char *val = line + 9;
            val[strcspn(val, "\r\n")] = '\0';
            if (*val) {
                snprintf(out, out_len, "%s", val);
                found = 1;
            }
            break;
        }
    }
    fclose(f);
    return found;
}

static void write_repo_dir(const char *dir) {
    char path[TETHER_PATH_MAX];
    data_path(path, sizeof path, "tether-app.conf");
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs("# Muse Tether app configuration.\n"
          "# repo_dir: the muse-tether git checkout the Check for updates\n"
          "# button fetches, rebuilds, and relaunches from.\n", f);
    fprintf(f, "repo_dir=%s\n", dir);
    fclose(f);
}

static void exe_dir_utf8(char *out, size_t out_len) {
    wchar_t wide[UPDATE_REPO_DIR_MAX];
    DWORD n = GetModuleFileNameW(NULL, wide, UPDATE_REPO_DIR_MAX);
    if (n == 0 || n >= UPDATE_REPO_DIR_MAX) {
        snprintf(out, out_len, ".");
        return;
    }
    wchar_t *slash = wcsrchr(wide, L'\\');
    if (slash) *slash = L'\0';
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)out_len, NULL, NULL);
}

static void exe_path_wide(wchar_t *out, size_t out_len) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)out_len);
    if (n == 0 || n >= out_len) out[0] = L'\0';
}

static void to_wide(const char *utf8, wchar_t *out, size_t out_len) {
    MultiByteToWideChar(CP_UTF8, 0, utf8 ? utf8 : "", -1, out, (int)out_len);
}

/* ---------- the update itself ---------- */

static void fail_with_output(const char *what, int rc, const char *out) {
    if (rc == -2)
        step("%s timed out, so the update stopped and nothing was changed.",
             what);
    else if (rc == -1)
        step("%s could not be started, so the update stopped and nothing "
             "was changed.", what);
    else
        step("%s failed (exit %d), so the update stopped and nothing was "
             "changed. The end of its output:\n%s", what, rc, tail_of(out, 1200));
}

static DWORD WINAPI update_main(LPVOID param) {
    (void)param;
    char repo[UPDATE_REPO_DIR_MAX];
    int recorded = read_repo_dir(repo, sizeof repo);
    if (!recorded) {
        exe_dir_utf8(repo, sizeof repo);
        write_repo_dir(repo);
        step("First update check: the checkout to update is recorded as "
             "%s (the folder this app runs from). To point it elsewhere, "
             "edit repo_dir in tether-app.conf in the Muse Tether data "
             "folder.", repo);
    }

    /* The checkout must be a git checkout with the repo's build. */
    wchar_t repo_w[UPDATE_REPO_DIR_MAX];
    to_wide(repo, repo_w, UPDATE_REPO_DIR_MAX);
    wchar_t probe[UPDATE_REPO_DIR_MAX + 16];
    _snwprintf(probe, UPDATE_REPO_DIR_MAX + 16, L"%s\\.git", repo_w);
    DWORD attr = GetFileAttributesW(probe);
    int is_checkout = (attr != INVALID_FILE_ATTRIBUTES) &&
                      (attr & FILE_ATTRIBUTE_DIRECTORY);
    _snwprintf(probe, UPDATE_REPO_DIR_MAX + 16, L"%s\\build.bat", repo_w);
    int has_build = GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES;
    if (!is_checkout || !has_build) {
        step("No developer checkout was found at %s: self-update needs a "
             "muse-tether git checkout with build.bat in it, and that "
             "folder has %s. Nothing was changed.",
             repo, !is_checkout ? "no .git folder" : "no build.bat");
        finish(UPDATE_FAILED);
        return 0;
    }

    char *out = (char *)malloc(256 * 1024);
    if (!out) {
        step("Out of memory starting the update check.");
        finish(UPDATE_FAILED);
        return 0;
    }

    step("Checking %s for updates: git fetch...", repo);
    int rc = run(out, 256 * 1024, 120000, "git -C \"%s\" fetch origin", repo);
    if (rc != 0) {
        fail_with_output("git fetch", rc, out);
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }

    char local[96], remote[96], line[8192];
    rc = run(line, sizeof line, 30000, "git -C \"%s\" rev-parse HEAD", repo);
    if (rc == 0) first_line(line, local, sizeof local); else local[0] = '\0';
    rc = run(line, sizeof line, 30000, "git -C \"%s\" rev-parse origin/main", repo);
    if (rc == 0) first_line(line, remote, sizeof remote); else remote[0] = '\0';
    if (!local[0] || !remote[0]) {
        step("git could not report the checkout's place and origin/main's, "
             "so the update stopped and nothing was changed.");
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }
    if (strcmp(local, remote) == 0) {
        step("You are up to date: this checkout and origin/main are both "
             "at %.12s.", local);
        free(out);
        finish(UPDATE_UP_TO_DATE);
        return 0;
    }

    rc = run(line, sizeof line, 30000,
             "git -C \"%s\" merge-base --is-ancestor HEAD origin/main", repo);
    if (rc != 0) {
        step("Origin/main is at %.12s and this checkout is at %.12s, but "
             "the checkout is not simply behind: it has local commits or a "
             "diverged history. The update stopped before changing "
             "anything. Sort the checkout out by hand, then check again.",
             remote, local);
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }

    step("New code is available (%.12s -> %.12s). Pulling it "
         "(git pull --ff-only)...", local, remote);
    rc = run(out, 256 * 1024, 120000,
             "git -C \"%s\" pull --ff-only origin main", repo);
    if (rc != 0) {
        fail_with_output("git pull", rc, out);
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }

    /* Set the running executable aside: a running exe cannot be
     * overwritten, but it can be renamed. The build then writes a
     * fresh exe at the original path. */
    wchar_t exe_w[UPDATE_REPO_DIR_MAX], old_w[UPDATE_REPO_DIR_MAX + 8];
    exe_path_wide(exe_w, UPDATE_REPO_DIR_MAX);
    _snwprintf(old_w, UPDATE_REPO_DIR_MAX + 8, L"%s", exe_w);
    size_t elen = wcslen(old_w);
    if (elen > 4 && _wcsicmp(old_w + elen - 4, L".exe") == 0)
        old_w[elen - 4] = L'\0';
    size_t olen = wcslen(old_w);
    _snwprintf(old_w + olen, UPDATE_REPO_DIR_MAX + 8 - olen, L".old.exe");
    DeleteFileW(old_w);
    if (!MoveFileW(exe_w, old_w)) {
        DWORD err = GetLastError();
        step("The new code is pulled, but Windows would not set the "
             "running app aside for the rebuild (error %lu), so the "
             "build was not attempted. Build by hand and restart when "
             "ready.", (unsigned long)err);
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }

    step("Rebuilding (build.bat)...");
    rc = run(out, 256 * 1024, 600000, "cd /d \"%s\" && build.bat", repo);
    if (rc != 0) {
        /* build.bat needs cl.exe on PATH. If this window was not
         * started from a Developer Command Prompt, try once more
         * through the VS 2022 Build Tools environment, via a small
         * script so the quoting survives cmd.exe. */
        const wchar_t *vcvars =
            L"C:\\Program Files (x86)\\Microsoft Visual Studio\\2022\\"
            L"BuildTools\\VC\\Auxiliary\\Build\\vcvarsall.bat";
        if (GetFileAttributesW(vcvars) != INVALID_FILE_ATTRIBUTES) {
            char script[TETHER_PATH_MAX];
            data_path(script, sizeof script, "update-build.bat");
            FILE *f = fopen(script, "w");
            if (f) {
                fprintf(f, "@echo off\ncall \"%ls\" x64\ncd /d \"%s\"\n"
                           "call build.bat\n", vcvars, repo);
                fclose(f);
                step("The plain build did not finish; trying again with "
                     "the Visual Studio build tools environment...");
                rc = run(out, 256 * 1024, 600000, "call \"%s\"", script);
            }
        }
    }
    if (rc != 0) {
        /* Put the previous executable back: the user keeps a working
         * app, this one, still running from memory. */
        if (GetFileAttributesW(exe_w) != INVALID_FILE_ATTRIBUTES)
            DeleteFileW(exe_w);
        MoveFileW(old_w, exe_w);
        step("The build failed, so the previous version was put back "
             "and is still the one running; nothing was lost. The end "
             "of the build output:\n%s", tail_of(out, 1500));
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }

    step("Build succeeded. Relaunching Muse Tether into the new "
         "version (%.12s).", remote);
    free(out);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    wchar_t repo_w2[UPDATE_REPO_DIR_MAX];
    to_wide(repo, repo_w2, UPDATE_REPO_DIR_MAX);
    if (CreateProcessW(exe_w, NULL, NULL, NULL, FALSE, 0, NULL,
                       repo_w2, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        finish(UPDATE_RELAUNCHING);
        return 0;
    }
    DWORD err = GetLastError();
    step("The new version is built, but Windows could not start it "
         "(error %lu). It is ready at the checkout when you want it; "
         "this window is still the previous version.",
         (unsigned long)err);
    finish(UPDATE_FAILED);
    return 0;
}

int update_start(HWND notify) {
    if (InterlockedExchange(&g_running, 1) != 0) return -1;
    g_notify = notify;
    journal_line("update check requested");
    HANDLE th = CreateThread(NULL, 0, update_main, NULL, 0, NULL);
    if (!th) {
        InterlockedExchange(&g_running, 0);
        return -1;
    }
    CloseHandle(th);
    return 0;
}
