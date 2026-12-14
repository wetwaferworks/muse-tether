/* update.c - self-update for developer installs. See update.h.
 *
 * Two operations, both user-initiated from the window and reported
 * step by step there, and both journaled to app.journal:
 *
 *   CHECK (update_check_start): resolve the checkout (repo_dir in
 *   tether-app.conf; default: the folder this executable lives in,
 *   recorded on first use), git fetch, compare HEAD with
 *   origin/main. That is all. A check never disconnects the tether
 *   server, never pulls, and never builds: if the checkout is up to
 *   date, the window posts its up-to-date card and the connection
 *   stays up, untouched.
 *
 *   APPLY (update_apply_start): re-fetch and re-compare, because
 *   the world may have moved since the check. Only when the
 *   checkout is still behind and fast-forwardable does the apply
 *   ask the window, via SendMessageW(WM_TETHER_UPDATE_DISCONNECT),
 *   to disconnect the server cleanly, on the window's own thread.
 *   Then: git pull --ff-only, set the running executable aside (a
 *   running exe cannot be overwritten, but it can be renamed),
 *   build in the checkout, place the built binaries in the app's
 *   own working directory (the folder the current executable runs
 *   from; the same folder in the normal install, where repo_dir is
 *   the exe folder), relaunch from there, and, when a live
 *   connection was disconnected for the apply, leave the one-shot
 *   update_restore_connect marker so the new instance reconnects.
 *   A diverged checkout stops untouched, before any disconnect.
 *   A failed build puts the previous executable back and this one
 *   keeps running: the user is never left with nothing. A failed
 *   apply that had disconnected asks the still-running window to
 *   reconnect (WM_TETHER_UPDATE_RECONNECT) and clears the marker.
 *
 * Commands run through the server's own tether_run_shell (server/
 * core.c, linked into the app): the same process-spawning and
 * output-capture discipline, including the drain-after-exit fix.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/core.h"
#include "config.h"
#include "update.h"

static HWND g_notify;
static volatile LONG g_running;

#define PHASE_CHECK 0
#define PHASE_APPLY 1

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

/* repo_dir lives in tether-app.conf; all access goes through the
 * shared config module (app/config.h) so writes preserve the other
 * modules' keys. */
static int read_repo_dir(char *out, size_t out_len) {
    return mt_config_get("repo_dir", out, out_len);
}

static void write_repo_dir(const char *dir) {
    mt_config_set("repo_dir", dir);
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

/* Directory comparison for the build-into-the-working-directory
 * rule: case-insensitive, trailing separators ignored. */
static int dirs_equal(const char *a, const char *b) {
    char na[UPDATE_REPO_DIR_MAX], nb[UPDATE_REPO_DIR_MAX];
    snprintf(na, sizeof na, "%s", a ? a : "");
    snprintf(nb, sizeof nb, "%s", b ? b : "");
    size_t la = strlen(na), lb = strlen(nb);
    while (la > 0 && (na[la - 1] == '\\' || na[la - 1] == '/')) na[--la] = '\0';
    while (lb > 0 && (nb[lb - 1] == '\\' || nb[lb - 1] == '/')) nb[--lb] = '\0';
    return _stricmp(na, nb) == 0;
}

/* ---------- the disconnect / restore seams ---------- */

/* Ask the window to disconnect, on its own thread, and wait for
 * its answer. Returns one of the UPDATE_DISC_* values. With no
 * notify window there is no connection this module can know of,
 * so the answer is WAS_IDLE. */
static LRESULT request_disconnect(void) {
    if (!g_notify) return UPDATE_DISC_WAS_IDLE;
    return SendMessageW(g_notify, WM_TETHER_UPDATE_DISCONNECT, 0, 0);
}

/* Ask the still-running window to reconnect after a failed apply. */
static void request_reconnect(void) {
    if (g_notify)
        PostMessageW(g_notify, WM_TETHER_UPDATE_RECONNECT, 0, 0);
}

static void set_restore_marker(void) {
    mt_config_set(UPDATE_RESTORE_KEY, "1");
    journal_line("update restore marker set: the relaunched instance "
                 "should restore the connection");
}

static void clear_restore_marker(void) {
    mt_config_set(UPDATE_RESTORE_KEY, "");
}

int update_consume_restore_connect(void) {
    char val[16];
    if (!mt_config_get(UPDATE_RESTORE_KEY, val, sizeof val)) return 0;
    if (strcmp(val, "1") != 0) return 0;
    /* Clear first: the marker is spent whether or not the
     * reconnect then succeeds, so it can never loop. */
    clear_restore_marker();
    journal_line("update restore marker consumed by the relaunched "
                 "instance");
    return 1;
}

/* ---------- shared prologue: resolve, validate, fetch, compare ---------- */

/* Compare outcomes for the fetch/compare prologue. */
#define CMP_UP_TO_DATE 0
#define CMP_BEHIND 1
#define CMP_STOPPED 2 /* a step line was posted; finish UPDATE_FAILED */

/* Resolve the checkout, verify it looks like one, fetch, and
 * compare HEAD with origin/main. Posts the same step lines the old
 * single flow posted. On CMP_STOPPED the caller just finishes.
 * local/remote receive the short-or-full hashes when known. */
static int resolve_fetch_compare(char *repo, size_t repo_len,
                                 char *local, size_t local_len,
                                 char *remote, size_t remote_len,
                                 char **outp) {
    local[0] = '\0';
    remote[0] = '\0';
    *outp = NULL;
    int recorded = read_repo_dir(repo, repo_len);
    if (!recorded) {
        exe_dir_utf8(repo, repo_len);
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
        return CMP_STOPPED;
    }

    char *out = (char *)malloc(256 * 1024);
    if (!out) {
        step("Out of memory starting the update check.");
        return CMP_STOPPED;
    }
    *outp = out;

    step("Checking %s for updates: git fetch...", repo);
    int rc = run(out, 256 * 1024, 120000, "git -C \"%s\" fetch origin", repo);
    if (rc != 0) {
        /* fail_with_output is below; inline the same wording here. */
        if (rc == -2)
            step("git fetch timed out, so the update stopped and nothing "
                 "was changed.");
        else if (rc == -1)
            step("git fetch could not be started, so the update stopped "
                 "and nothing was changed.");
        else
            step("git fetch failed (exit %d), so the update stopped and "
                 "nothing was changed. The end of its output:\n%s",
                 rc, tail_of(out, 1200));
        return CMP_STOPPED;
    }

    char line[8192];
    rc = run(line, sizeof line, 30000, "git -C \"%s\" rev-parse HEAD", repo);
    if (rc == 0) first_line(line, local, local_len); else local[0] = '\0';
    rc = run(line, sizeof line, 30000, "git -C \"%s\" rev-parse origin/main", repo);
    if (rc == 0) first_line(line, remote, remote_len); else remote[0] = '\0';
    if (!local[0] || !remote[0]) {
        step("git could not report the checkout's place and origin/main's, "
             "so the update stopped and nothing was changed.");
        return CMP_STOPPED;
    }
    if (strcmp(local, remote) == 0) return CMP_UP_TO_DATE;

    rc = run(line, sizeof line, 30000,
             "git -C \"%s\" merge-base --is-ancestor HEAD origin/main", repo);
    if (rc != 0) {
        step("Origin/main is at %.12s and this checkout is at %.12s, but "
             "the checkout is not simply behind: it has local commits or a "
             "diverged history. The update stopped before changing "
             "anything. Sort the checkout out by hand, then check again.",
             remote, local);
        return CMP_STOPPED;
    }
    return CMP_BEHIND;
}

/* ---------- check phase: side-effect-free ---------- */

static int check_main(void) {
    char repo[UPDATE_REPO_DIR_MAX];
    char local[96], remote[96];
    char *out = NULL;
    int cmp = resolve_fetch_compare(repo, sizeof repo, local, sizeof local,
                                    remote, sizeof remote, &out);
    if (cmp == CMP_UP_TO_DATE) {
        step("You are up to date: this checkout and origin/main are both "
             "at %.12s. The tether connection was not touched.",
             local);
        free(out);
        finish(UPDATE_UP_TO_DATE);
        return 0;
    }
    if (cmp == CMP_BEHIND) {
        step("New code is available (%.12s -> %.12s). Nothing was "
             "changed and the tether connection was not touched. "
             "Use Update now to disconnect, pull, rebuild, and "
             "relaunch.", local, remote);
        free(out);
        finish(UPDATE_BEHIND);
        return 0;
    }
    free(out);
    finish(UPDATE_FAILED);
    return 0;
}

/* ---------- apply phase ---------- */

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

/* Copy one built binary from the checkout into the app's working
 * directory, for installs where repo_dir is not the exe folder.
 * Returns 1 on success. */
static int copy_built_binary(const wchar_t *repo_w, const wchar_t *exe_dir_w,
                             const wchar_t *name, int replace) {
    wchar_t src[UPDATE_REPO_DIR_MAX + 64], dst[UPDATE_REPO_DIR_MAX + 64];
    _snwprintf(src, UPDATE_REPO_DIR_MAX + 64, L"%s\\%s", repo_w, name);
    _snwprintf(dst, UPDATE_REPO_DIR_MAX + 64, L"%s\\%s", exe_dir_w, name);
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) return 0;
    if (replace) DeleteFileW(dst);
    return CopyFileW(src, dst, FALSE) != 0;
}

static int apply_main(void) {
    char repo[UPDATE_REPO_DIR_MAX];
    char local[96], remote[96];
    char *out = NULL;
    int cmp = resolve_fetch_compare(repo, sizeof repo, local, sizeof local,
                                    remote, sizeof remote, &out);
    if (cmp == CMP_UP_TO_DATE) {
        /* The race guard: a check said behind, but by apply time
         * there is nothing to do, so nothing is disconnected. */
        step("You are up to date: this checkout and origin/main are both "
             "at %.12s. Nothing was disconnected.", local);
        free(out);
        finish(UPDATE_UP_TO_DATE);
        return 0;
    }
    if (cmp != CMP_BEHIND) {
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }

    /* The point of no return for the connection, and the first
     * moment a disconnect is justified: confirmed behind and
     * fast-forwardable, about to pull and rebuild, which replaces
     * tether-server.exe as well as this app. */
    step("New code is available (%.12s -> %.12s). Applying it now.",
         local, remote);
    LRESULT disc = request_disconnect();
    if (disc == UPDATE_DISC_REFUSED) {
        step("The window would not disconnect the tether server, so "
             "the update stopped before changing anything. The "
             "checkout was not pulled.");
        free(out);
        finish(UPDATE_FAILED);
        return 0;
    }
    int was_connected = (disc == UPDATE_DISC_WAS_CONNECTED);
    if (was_connected)
        step("Disconnected the tether server for the rebuild: the "
             "update also replaces tether-server.exe, which cannot "
             "be overwritten while it is running. The connection "
             "will be restored after the relaunch.");
    /* From here on, a failure that leaves this instance running
     * also asks it to reconnect (see the failure exits below). */

    int rc = run(out, 256 * 1024, 120000,
                 "git -C \"%s\" pull --ff-only origin main", repo);
    if (rc != 0) {
        fail_with_output("git pull", rc, out);
        free(out);
        if (was_connected) request_reconnect();
        finish(UPDATE_FAILED);
        return 0;
    }
    step("Pulled the new code (git pull --ff-only).");

    /* Set the running executable aside: a running exe cannot be
     * overwritten, but it can be renamed. The build then writes a
     * fresh exe at the original path (when the checkout is the exe
     * folder, the normal case), or the fresh binary is copied into
     * the exe folder after the build (below). */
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
        if (was_connected) request_reconnect();
        finish(UPDATE_FAILED);
        return 0;
    }

    step("Rebuilding (build.bat)...");
    rc = run(out, 256 * 1024, 600000, "cd /d \"%s\" && build.bat", repo);
    if (rc != 0) {
        /* If the plain build did not finish, try once more
         * through the VS 2022 Build Tools environment, via a small
         * script so the quoting survives cmd.exe: build.bat drives
         * CMake, and the vcvars environment gives that retry the
         * Visual Studio generator and cl.exe on PATH. */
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
        if (was_connected) request_reconnect();
        finish(UPDATE_FAILED);
        return 0;
    }

    /* Build into the app's own working directory: build.bat wrote
     * the binaries into the checkout. When the checkout is not the
     * folder this executable runs from, carry the fresh binaries
     * there now (the server is disconnected, so its exe can be
     * replaced), so the relaunched app and its server are the new
     * build in the folder the app actually runs from. */
    char exe_dir[UPDATE_REPO_DIR_MAX];
    exe_dir_utf8(exe_dir, sizeof exe_dir);
    if (!dirs_equal(repo, exe_dir)) {
        wchar_t repo_w[UPDATE_REPO_DIR_MAX], exe_dir_w[UPDATE_REPO_DIR_MAX];
        to_wide(repo, repo_w, UPDATE_REPO_DIR_MAX);
        to_wide(exe_dir, exe_dir_w, UPDATE_REPO_DIR_MAX);
        /* The app exe's destination is exe_w itself, which was set
         * aside above, so there is nothing to delete first. */
        wchar_t src[UPDATE_REPO_DIR_MAX + 64];
        _snwprintf(src, UPDATE_REPO_DIR_MAX + 64, L"%s\\muse-tether-app.exe",
                   repo_w);
        if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES ||
            !CopyFileW(src, exe_w, FALSE)) {
            if (GetFileAttributesW(exe_w) != INVALID_FILE_ATTRIBUTES)
                DeleteFileW(exe_w);
            MoveFileW(old_w, exe_w);
            step("The build succeeded in the checkout, but the new "
                 "app could not be placed in the folder this app "
                 "runs from (%s), so the previous version was put "
                 "back and is still the one running.", exe_dir);
            free(out);
            if (was_connected) request_reconnect();
            finish(UPDATE_FAILED);
            return 0;
        }
        if (!copy_built_binary(repo_w, exe_dir_w, L"tether-server.exe", 1))
            step("Note: the new tether-server.exe could not be placed "
                 "in %s; the relaunched app keeps the server binary "
                 "already there.", exe_dir);
        else
            step("Placed the rebuilt binaries in the folder this app "
                 "runs from (%s).", exe_dir);
    }

    /* Leave the restore marker before relaunching, and only when a
     * live connection was actually disconnected for this apply. */
    if (was_connected) set_restore_marker();

    step("Build succeeded. Relaunching Muse Tether into the new "
         "version (%.12s).", remote);
    free(out);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    /* The new instance's working directory is the app's own folder
     * when the checkout differs from it; CreateProcessW's
     * lpCurrentDirectory is the relaunched process's cwd, and the
     * binary path is exe_w in that same folder either way. */
    wchar_t exe_dir_w2[UPDATE_REPO_DIR_MAX];
    to_wide(exe_dir, exe_dir_w2, UPDATE_REPO_DIR_MAX);
    if (CreateProcessW(exe_w, NULL, NULL, NULL, FALSE, 0, NULL,
                       exe_dir_w2, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        finish(UPDATE_RELAUNCHING);
        return 0;
    }
    DWORD err = GetLastError();
    clear_restore_marker();
    step("The new version is built, but Windows could not start it "
         "(error %lu). It is ready at the checkout when you want it; "
         "this window is still the previous version.",
         (unsigned long)err);
    if (was_connected) request_reconnect();
    finish(UPDATE_FAILED);
    return 0;
}

/* ---------- thread entry / starters ---------- */

static DWORD WINAPI update_thread(LPVOID param) {
    int phase = (int)(INT_PTR)param;
    if (phase == PHASE_APPLY) return (DWORD)apply_main();
    return (DWORD)check_main();
}

static int start_phase(HWND notify, int phase) {
    if (InterlockedExchange(&g_running, 1) != 0) return -1;
    g_notify = notify;
    journal_line(phase == PHASE_APPLY ? "update apply requested"
                                      : "update check requested");
    HANDLE th = CreateThread(NULL, 0, update_thread,
                             (LPVOID)(INT_PTR)phase, 0, NULL);
    if (!th) {
        InterlockedExchange(&g_running, 0);
        return -1;
    }
    CloseHandle(th);
    return 0;
}

int update_check_start(HWND notify) { return start_phase(notify, PHASE_CHECK); }

int update_apply_start(HWND notify) { return start_phase(notify, PHASE_APPLY); }

int update_start(HWND notify) { return update_check_start(notify); }

int update_is_running(void) { return g_running ? 1 : 0; }
