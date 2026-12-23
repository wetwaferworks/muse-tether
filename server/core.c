/* core.c - see core.h. Platform specifics sit behind #ifdef _WIN32 so
 * the core builds and runs on Linux (the bench, and the future second
 * node) as well as on Windows (the primary target). */
#ifndef _WIN32
#define _GNU_SOURCE /* gmtime_r, nanosleep, get_nprocs under -std=c17 */
#endif
#include "core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/sysinfo.h>
#include <sys/statvfs.h>
#endif
#endif

/* ---------- small helpers ---------- */

static void copy_str(char *dst, size_t dst_len, const char *src) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void join_path(char *out, size_t out_len, const char *dir, const char *name) {
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    size_t dlen = strlen(dir);
    if (dlen && dir[dlen - 1] == sep)
        snprintf(out, out_len, "%s%s", dir, name);
    else
        snprintf(out, out_len, "%s%c%s", dir, sep, name);
}

static void make_dir(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0700);
#endif
}

void tether_now_utc(char *out, size_t out_len) {
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    strftime(out, out_len, "%Y-%m-%dT%H:%M:%SZ", &tmv);
}

void tether_oneline(char *dst, size_t dst_len, const char *src, size_t max_len) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = 0;
    while (src[n] && n < max_len && n + 1 < dst_len) {
        char c = src[n];
        dst[n] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
        n++;
    }
    dst[n] = '\0';
}

/* ---------- configuration ---------- */

void tether_data_dir(char *out, size_t out_len) {
    const char *env = getenv("MUSE_TETHER_HOME");
    if (env && *env) {
        copy_str(out, out_len, env);
        return;
    }
#ifdef _WIN32
    const char *local = getenv("LOCALAPPDATA");
    if (local && *local) {
        snprintf(out, out_len, "%s\\MuseTether", local);
        return;
    }
    copy_str(out, out_len, "C:\\MuseTether");
#else
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(out, out_len, "%s/.muse-tether", home);
        return;
    }
    copy_str(out, out_len, ".muse-tether");
#endif
}

int tether_config_load(TetherConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->permission_mode = PERM_ASK_FIRST;
    tether_data_dir(cfg->data_dir, sizeof cfg->data_dir);
    make_dir(cfg->data_dir);
    join_path(cfg->journal_path, sizeof cfg->journal_path, cfg->data_dir, "tether.journal");
    join_path(cfg->grants_path, sizeof cfg->grants_path, cfg->data_dir, "grants.txt");
    join_path(cfg->requests_path, sizeof cfg->requests_path, cfg->data_dir, "permission-requests.log");
    join_path(cfg->pairing_request_path, sizeof cfg->pairing_request_path, cfg->data_dir, "pairing-request.txt");
    join_path(cfg->pairing_decision_path, sizeof cfg->pairing_decision_path, cfg->data_dir, "pairing-decision.txt");
    join_path(cfg->paired_clients_path, sizeof cfg->paired_clients_path, cfg->data_dir, "paired-clients.txt");
    join_path(cfg->stop_path, sizeof cfg->stop_path, cfg->data_dir, "tether.stop");
    join_path(cfg->conf_path, sizeof cfg->conf_path, cfg->data_dir, "tether.conf");
    join_path(cfg->carl_gate_path, sizeof cfg->carl_gate_path, cfg->data_dir, "carl-gate.txt");

    cfg->listen_enabled = 0;
    cfg->listen_port = TETHER_DEFAULT_LISTEN_PORT;
    cfg->pairing_token[0] = '\0';
    cfg->file_root_count = 0;
    cfg->build_count = 0;
    cfg->task_driver_count = 0;
    cfg->browser_downloads_root[0] = '\0';
    cfg->browser_downloads_is_root = 0;
    cfg->browser_exe[0] = '\0';
    cfg->browser_profile_count = 0;

    /* tether.conf: key=value lines (docs/PHASE2.md section 2.3). */
    FILE *f = fopen(cfg->conf_path, "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char *key = line;
            char *val = eq + 1;
            while (*val == ' ' || *val == '\t') val++;
            val[strcspn(val, "\r\n")] = '\0';
            if (strcmp(key, "permission_mode") == 0) {
                if (strcmp(val, "always-allow") == 0) cfg->permission_mode = PERM_ALWAYS_ALLOW;
                else if (strcmp(val, "ask-first") == 0) cfg->permission_mode = PERM_ASK_FIRST;
            } else if (strcmp(key, "file_root") == 0) {
                if (*val && cfg->file_root_count < TETHER_MAX_ROOTS) {
                    copy_str(cfg->file_roots[cfg->file_root_count],
                             TETHER_PATH_MAX, val);
                    cfg->file_root_count++;
                }
            } else if (strcmp(key, "browser_downloads_root") == 0) {
                /* F-13: kept raw here; canonicalized below, with
                 * the file roots, and appended to them there. */
                if (*val)
                    copy_str(cfg->browser_downloads_root,
                             TETHER_PATH_MAX, val);
            } else if (strcmp(key, "browser_exe") == 0) {
                if (*val)
                    copy_str(cfg->browser_exe, TETHER_PATH_MAX, val);
            } else if (strncmp(key, "browser_profile.", 16) == 0 && key[16]) {
                /* F-12: browser_profile.<name>=<user-data dir>.
                 * Name validity is browser.c's check, applied at
                 * lookup time; an empty dir is not a profile. */
                if (*val && cfg->browser_profile_count < TETHER_MAX_PROFILES) {
                    TetherBrowserProfile *p =
                        &cfg->browser_profiles[cfg->browser_profile_count];
                    copy_str(p->name, sizeof p->name, key + 16);
                    copy_str(p->user_data_dir, TETHER_PATH_MAX, val);
                    cfg->browser_profile_count++;
                }
            } else if (strncmp(key, "build.", 6) == 0 && key[6]) {
                if (*val && cfg->build_count < TETHER_MAX_BUILDS) {
                    TetherBuildCmd *b = &cfg->builds[cfg->build_count];
                    copy_str(b->name, sizeof b->name, key + 6);
                    copy_str(b->command, sizeof b->command, val);
                    cfg->build_count++;
                }
            } else if (strncmp(key, "task_driver.", 12) == 0 && key[12]) {
                /* Task system: task_driver.<name>=<command line>,
                 * a driver a task_create may dispatch a brief to
                 * (server/tasks.c). Oneshot semantics only; a name
                 * with no command is not a driver. */
                if (*val && cfg->task_driver_count < TETHER_MAX_TASK_DRIVERS) {
                    TetherTaskDriver *d =
                        &cfg->task_drivers[cfg->task_driver_count];
                    copy_str(d->name, sizeof d->name, key + 12);
                    copy_str(d->command, sizeof d->command, val);
                    cfg->task_driver_count++;
                }
            } else if (strcmp(key, "listen") == 0) {
                if (strcmp(val, "on") == 0) cfg->listen_enabled = 1;
                else if (strcmp(val, "off") == 0) cfg->listen_enabled = 0;
            } else if (strcmp(key, "listen_port") == 0) {
                int p = atoi(val);
                if (p > 0 && p < 65536) cfg->listen_port = p;
            } else if (strcmp(key, "pairing_token") == 0) {
                copy_str(cfg->pairing_token, sizeof cfg->pairing_token, val);
            }
        }
        fclose(f);
    } else {
        /* First run: write a starter config the owner can read and edit. */
        FILE *w = fopen(cfg->conf_path, "w");
        if (w) {
            fputs("# Muse Tether configuration. One key=value per line.\n"
                  "# permission_mode: ask-first (default) or always-allow.\n"
                  "# ask-first runs a gated call only when a pattern in\n"
                  "# grants.txt matches its gate subject; anything else is\n"
                  "# recorded in permission-requests.log and refused.\n"
                  "# always-allow is the owner's own trust choice.\n"
                  "# The Carl allow-all gate is separate state (the\n"
                  "# carl-gate.txt file, opened and closed only by\n"
                  "# the local action: tether-server carl-gate open).\n"
                  "permission_mode=ask-first\n"
                  "# file_root: a directory the file tools may touch.\n"
                  "# Repeat the line for more roots. None configured\n"
                  "# means the file tools refuse every call.\n"
                  "# build.<name>=<command line>: a named build the\n"
                  "# run_build tool may run, e.g. build.app=build.bat\n"
                  "# task_driver.<name>=<command line>: a driver the\n"
                  "# task_create tool may dispatch a task brief to.\n"
                  "# The brief arrives on the driver's stdin and its\n"
                  "# stdout is recorded as the task's answer.\n"
                  "# browser_downloads_root=<dir>: where the browser\n"
                  "# downloads files (F-13). It joins the file roots\n"
                  "# above, so list_dir/read_file reach downloads.\n"
                  "# browser_exe=<path>: the browser program the\n"
                  "# browser_open tool launches (F-11).\n"
                  "# browser_profile.<name>=<user-data dir>: a named\n"
                  "# browser profile (F-12), isolated per name.\n"
                  "# listen=off (default) or on: the tailnet listener.\n"
                  "# It binds the machine's Tailscale address only and\n"
                  "# requires pairing_token below (no spaces in it).\n"
                  "# A client may instead pair with a short code the\n"
                  "# owner approves in the app; the credential it\n"
                  "# receives is kept only as a hash in\n"
                  "# paired-clients.txt, and the token below remains\n"
                  "# the fallback path.\n"
                  "listen=off\n"
                  "# pairing_token=\n", w);
            fclose(w);
        }
    }

    /* Canonicalize the file roots; a root that cannot be resolved
     * is dropped (fail closed: it confers no access). */
    {
        int kept = 0;
        for (int i = 0; i < cfg->file_root_count; i++) {
            char canon[TETHER_PATH_MAX];
            if (tether_canonicalize(cfg->file_roots[i], canon, sizeof canon)) {
                if (kept != i)
                    copy_str(cfg->file_roots[kept], TETHER_PATH_MAX, canon);
                kept++;
            }
        }
        cfg->file_root_count = kept;
    }

    /* F-13: canonicalize the downloads root and append it to the
     * file roots when a slot remains and it is not already a root.
     * A root that cannot be resolved confers no access (fail
     * closed), and a full root table is reported by browser_status
     * through browser_downloads_is_root, never silently widened. */
    if (cfg->browser_downloads_root[0]) {
        char canon[TETHER_PATH_MAX];
        if (tether_canonicalize(cfg->browser_downloads_root, canon,
                                sizeof canon)) {
            copy_str(cfg->browser_downloads_root, TETHER_PATH_MAX, canon);
            int already = 0;
            for (int i = 0; i < cfg->file_root_count; i++)
                if (strcmp(cfg->file_roots[i], canon) == 0) already = 1;
            if (already) {
                cfg->browser_downloads_is_root = 1;
            } else if (cfg->file_root_count < TETHER_MAX_ROOTS) {
                copy_str(cfg->file_roots[cfg->file_root_count],
                         TETHER_PATH_MAX, canon);
                cfg->file_root_count++;
                cfg->browser_downloads_is_root = 1;
            }
        } else {
            cfg->browser_downloads_root[0] = '\0';
        }
    }

    /* Environment override wins (used by tests and one-off runs). */
    const char *env_mode = getenv("MUSE_TETHER_PERMISSION_MODE");
    if (env_mode) {
        if (strcmp(env_mode, "always-allow") == 0) cfg->permission_mode = PERM_ALWAYS_ALLOW;
        else if (strcmp(env_mode, "ask-first") == 0) cfg->permission_mode = PERM_ASK_FIRST;
    }
    return 1;
}

/* ---------- journal ---------- */

void tether_journal(const TetherConfig *cfg, const char *tool,
                    const char *args_summary, const char *result_summary) {
    FILE *f = fopen(cfg->journal_path, "a");
    if (!f) return;
    char now[32];
    tether_now_utc(now, sizeof now);
    fprintf(f, "%s\t%s\t%s\t%s\n", now,
            tool ? tool : "-", args_summary ? args_summary : "-",
            result_summary ? result_summary : "-");
    fclose(f);
}

int tether_kill_switch_engaged(const TetherConfig *cfg) {
    FILE *f = fopen(cfg->stop_path, "r");
    if (f) {
        fclose(f);
        return 1;
    }
    return 0;
}

/* ---------- permissions ---------- */

/* A grant pattern matches when the command equals the pattern, or the
 * pattern ends in '*' and the command starts with the pattern's
 * prefix. Patterns are read fresh on every check so the owner can edit
 * grants.txt while the server runs. */
static int pattern_matches(const char *pattern, const char *command) {
    size_t plen = strlen(pattern);
    if (plen == 0) return 0;
    if (pattern[plen - 1] == '*')
        return strncmp(command, pattern, plen - 1) == 0;
    return strcmp(command, pattern) == 0;
}

static int grants_match(const TetherConfig *cfg, const char *command) {
    FILE *f = fopen(cfg->grants_path, "r");
    if (!f) return 0;
    char line[1024];
    int matched = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#') continue;
        if (pattern_matches(p, command)) { matched = 1; break; }
    }
    fclose(f);
    return matched;
}

/* ---------- the Carl allow-all gate ----------
 * See core.h for the design. The state file is parsed fresh on
 * every call: the first meaningful line decides open/closed,
 * pattern= lines after it scope the gate when present. */

#define CARL_GATE_MAX_PATTERNS 32

static int carl_gate_read(const TetherConfig *cfg, int *is_open,
                          int *pattern_count, const char *subject,
                          int *subject_covered) {
    if (is_open) *is_open = 0;
    if (pattern_count) *pattern_count = 0;
    if (subject_covered) *subject_covered = 0;
    FILE *f = fopen(cfg->carl_gate_path, "r");
    if (!f) return 0;
    char line[1024];
    int open = 0, patterns = 0, covered = 0, decided = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#') continue;
        if (!decided) {
            decided = 1;
            if (strcmp(p, "open") != 0) break; /* fail closed */
            open = 1;
            continue;
        }
        if (strncmp(p, "pattern=", 8) == 0 && p[8]) {
            patterns++;
            if (subject && pattern_matches(p + 8, subject)) covered = 1;
        }
    }
    fclose(f);
    if (is_open) *is_open = open;
    if (pattern_count) *pattern_count = patterns;
    if (subject_covered)
        *subject_covered = open && (patterns == 0 || covered);
    return open;
}

int tether_carl_gate_open(const TetherConfig *cfg) {
    int open = 0;
    carl_gate_read(cfg, &open, NULL, NULL, NULL);
    return open;
}

/* The gate half of a permission check: when the gate covers the
 * subject, journal the allow (in addition to the dispatcher's
 * own per-call line) and return 1. */
static int carl_gate_allows(const TetherConfig *cfg, const char *origin,
                              const char *subject) {
    int covered = 0;
    carl_gate_read(cfg, NULL, NULL, subject, &covered);
    if (!covered) return 0;
    char one[512];
    if (origin) {
        char joined[640];
        snprintf(joined, sizeof joined, "[%s] %s", origin, subject);
        tether_oneline(one, sizeof one, joined, sizeof one - 1);
    } else {
        tether_oneline(one, sizeof one, subject, sizeof one - 1);
    }
    tether_journal(cfg, "carl-gate", one,
                   "allowed under the Carl allow-all gate");
    return 1;
}

int tether_carl_gate_set(TetherConfig *cfg, int open) {
    /* Preserve any pattern= lines across the cycle: JD's scope
     * survives an open/close, only the state line changes. */
    char patterns[CARL_GATE_MAX_PATTERNS][512];
    int npat = 0;
    FILE *f = fopen(cfg->carl_gate_path, "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof line, f) && npat < CARL_GATE_MAX_PATTERNS) {
            line[strcspn(line, "\r\n")] = '\0';
            char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            if (strncmp(p, "pattern=", 8) == 0 && p[8]) {
                copy_str(patterns[npat], sizeof patterns[npat], p + 8);
                npat++;
            }
        }
        fclose(f);
    }
    f = fopen(cfg->carl_gate_path, "w");
    if (!f) return 0;
    fputs("# Muse Tether Carl allow-all gate. Written by the local\n"
          "# gate action (tether-server carl-gate open|close); the\n"
          "# first meaningful line is the state. pattern= lines scope\n"
          "# the gate to matching gate subjects (grants.txt matcher).\n",
          f);
    fputs(open ? "open\n" : "closed\n", f);
    for (int i = 0; i < npat; i++) fprintf(f, "pattern=%s\n", patterns[i]);
    fclose(f);
    tether_journal(cfg, "carl-gate",
                   open ? "open (local action)" : "close (local action)",
                   open ? "Carl allow-all gate opened by local action"
                        : "Carl allow-all gate closed by local action");
    return 1;
}

void tether_gate_status_text(const TetherConfig *cfg, char *out,
                             size_t out_len) {
    if (!out || out_len == 0) return;
    int open = 0, patterns = 0;
    carl_gate_read(cfg, &open, &patterns, NULL, NULL);
    snprintf(out, out_len,
             "permission_mode: %s\n"
             "carl_gate: %s\n"
             "carl_gate_patterns: %d\n"
             "file_roots: %d\n",
             cfg->permission_mode == PERM_ALWAYS_ALLOW
                 ? "always-allow" : "ask-first",
             open ? (patterns ? "open (pattern-scoped)" : "open (allow-all)")
                  : "closed",
             patterns, cfg->file_root_count);
}

int tether_permission_check(const TetherConfig *cfg, const char *command) {
    if (cfg->permission_mode == PERM_ALWAYS_ALLOW) return 1;
    if (carl_gate_allows(cfg, NULL, command)) return 1;
    if (grants_match(cfg, command)) return 1;
    /* Fail closed, and leave a record the owner can act on. */
    FILE *f = fopen(cfg->requests_path, "a");
    if (f) {
        char now[32];
        char one[512];
        tether_now_utc(now, sizeof now);
        tether_oneline(one, sizeof one, command, sizeof one - 1);
        fprintf(f, "%s\tPENDING\t%s\n", now, one);
        fclose(f);
    }
    return 0;
}

int tether_permission_check_from(const TetherConfig *cfg,
                                 const char *origin,
                                 const char *subject) {
    if (cfg->permission_mode == PERM_ALWAYS_ALLOW) return 1;
    if (carl_gate_allows(cfg, origin, subject)) return 1;
    if (grants_match(cfg, subject)) return 1;
    /* Fail closed, and leave a record the owner can act on. The
     * four-field form (docs/PHASE2.md section 2.4) carries the
     * origin so the app can show where the call came from. */
    FILE *f = fopen(cfg->requests_path, "a");
    if (f) {
        char now[32];
        char one[512];
        tether_now_utc(now, sizeof now);
        tether_oneline(one, sizeof one, subject, sizeof one - 1);
        fprintf(f, "%s\tPENDING\t%s\t%s\n", now,
                origin ? origin : "stdio", one);
        fclose(f);
    }
    return 0;
}

/* ---------- path confinement ---------- */

int tether_canonicalize(const char *path, char *out, size_t out_len) {
    if (!path || !*path || !out || out_len == 0) return 0;
#ifdef _WIN32
    /* GetFullPathNameA normalizes "." and ".." but does not resolve
     * junctions; POSIX realpath below resolves symlinks fully
     * (docs/PHASE2.md section 2.5 states this limitation). */
    char buf[TETHER_PATH_MAX];
    DWORD n = GetFullPathNameA(path, (DWORD)sizeof buf, buf, NULL);
    if (n == 0 || n >= sizeof buf) return 0;
    copy_str(out, out_len, buf);
    return 1;
#else
    char buf[4096];
    if (!realpath(path, buf)) return 0;
    if (strlen(buf) >= out_len) return 0;
    copy_str(out, out_len, buf);
    return 1;
#endif
}

/* Boundary-aware: path is inside root when it equals root or
 * begins with root followed by the separator. */
static int path_within(const char *root, const char *path) {
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    size_t rl = strlen(root);
    if (rl == 0) return 0;
    if (strcmp(path, root) == 0) return 1;
    if (root[rl - 1] == sep) return strncmp(path, root, rl) == 0;
    return strncmp(path, root, rl) == 0 && path[rl] == sep;
}

int tether_confine_path(const TetherConfig *cfg, const char *path,
                        char *out, size_t out_len) {
    if (!cfg || !path || !*path || !out || out_len == 0) return 0;
    if (cfg->file_root_count == 0) return 0;
    char canon[TETHER_PATH_MAX];
    if (!tether_canonicalize(path, canon, sizeof canon)) {
        /* The leaf may not exist yet (write_file): canonicalize
         * the parent and re-join the leaf name. */
#ifdef _WIN32
        const char sep = '\\';
#else
        const char sep = '/';
#endif
        const char *slash = strrchr(path, sep);
#ifdef _WIN32
        if (!slash) slash = strrchr(path, '/');
#endif
        if (!slash || slash[1] == '\0') return 0;
        char parent[TETHER_PATH_MAX];
        size_t plen = (size_t)(slash - path);
        if (plen == 0) plen = 1; /* "/leaf": parent is the root dir */
        if (plen >= sizeof parent) return 0;
        memcpy(parent, path, plen);
        parent[plen] = '\0';
        char pcanon[TETHER_PATH_MAX];
        if (!tether_canonicalize(parent, pcanon, sizeof pcanon)) return 0;
        if (snprintf(canon, sizeof canon, "%s%c%s", pcanon, sep,
                     slash + 1) >= (int)sizeof canon)
            return 0;
    }
    for (int i = 0; i < cfg->file_root_count; i++) {
        if (path_within(cfg->file_roots[i], canon)) {
            copy_str(out, out_len, canon);
            return 1;
        }
    }
    return 0;
}

/* ---------- process execution ---------- */

#ifdef _WIN32

int tether_run_argv(const char *const *argv, int timeout_ms,
                    char *out, size_t out_len, int *truncated) {
    /* Build a single command line, quoting arguments that need it. */
    char cmdline[8192];
    size_t used = 0;
    cmdline[0] = '\0';
    for (int i = 0; argv && argv[i]; i++) {
        const char *a = argv[i];
        int quote = strchr(a, ' ') != NULL || strchr(a, '\t') != NULL || *a == '\0';
        int n = snprintf(cmdline + used, sizeof cmdline - used, "%s%s%s%s",
                         i ? " " : "", quote ? "\"" : "", a, quote ? "\"" : "");
        if (n < 0 || (size_t)n >= sizeof cmdline - used) return -1;
        used += (size_t)n;
    }
    return tether_run_shell(cmdline, timeout_ms, out, out_len, truncated);
}

int tether_run_shell(const char *command, int timeout_ms,
                     char *out, size_t out_len, int *truncated) {
    if (truncated) *truncated = 0;
    if (out_len) out[0] = '\0';
    if (!command || timeout_ms <= 0) return -1;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    char full[8192];
    snprintf(full, sizeof full, "cmd.exe /C %s", command);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    if (!CreateProcessA(NULL, full, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) {
        CloseHandle(rd);
        CloseHandle(wr);
        return -1;
    }
    CloseHandle(wr);

    size_t len = 0;
    DWORD waited = 0;
    int timed_out = 0;
    int exited = 0;
    for (;;) {
        /* Read everything the pipe currently holds. This pass also
         * runs after the child has exited: output the child wrote
         * before dying sits in the pipe buffer, and stopping the
         * moment the process exits loses it. That race is why short
         * commands (echo) came back empty while slow ones did not
         * (Cortana's setup report, issue 2). */
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break;
            if (avail == 0) break;
            char chunk[2048];
            DWORD want = avail < sizeof chunk ? avail : (DWORD)sizeof chunk;
            DWORD got = 0;
            if (!ReadFile(rd, chunk, want, &got, NULL) || got == 0) break;
            if (out_len) {
                size_t room = (len + 1 < out_len) ? out_len - 1 - len : 0;
                size_t take = got < room ? got : room;
                memcpy(out + len, chunk, take);
                len += take;
                out[len] = '\0';
                if (take < got && truncated) *truncated = 1;
            }
        }
        if (exited) {
            /* The child is gone and the pipe read empty above. A
             * grandchild can still hold the write end and deliver a
             * late trickle, so require a short quiet window (or a
             * broken pipe, meaning every write end is closed) before
             * calling the output complete. */
            int quiet = 0;
            for (int i = 0; i < 5 && !quiet; i++) {
                DWORD avail = 0;
                if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) {
                    quiet = 1; /* pipe broken: nothing more can arrive */
                } else if (avail > 0) {
                    break; /* more output: go read it */
                } else if (i == 4) {
                    quiet = 1;
                } else {
                    Sleep(10);
                }
            }
            if (quiet) break;
            continue;
        }
        DWORD wr2 = WaitForSingleObject(pi.hProcess, 50);
        if (wr2 == WAIT_OBJECT_0) {
            exited = 1; /* loop back and drain before returning */
            continue;
        }
        waited += 50;
        if ((int)waited >= timeout_ms) {
            timed_out = 1;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            exited = 1; /* drain whatever it wrote before dying */
        }
    }
    CloseHandle(rd);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (timed_out) return -2;
    return (int)code;
}

#else /* POSIX */

int tether_run_argv(const char *const *argv, int timeout_ms,
                    char *out, size_t out_len, int *truncated) {
    if (truncated) *truncated = 0;
    if (out_len) out[0] = '\0';
    if (!argv || !argv[0] || timeout_ms <= 0) return -1;

    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(pipefd[1]);
    int flags = fcntl(pipefd[0], F_GETFL, 0);
    fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);

    size_t len = 0;
    int status = 0;
    int elapsed = 0;
    int timed_out = 0;
    int child_done = 0;
    for (;;) {
        char chunk[2048];
        ssize_t got = read(pipefd[0], chunk, sizeof chunk);
        if (got > 0) {
            if (out_len) {
                size_t room = (len + 1 < out_len) ? out_len - 1 - len : 0;
                size_t take = (size_t)got < room ? (size_t)got : room;
                memcpy(out + len, chunk, take);
                len += take;
                out[len] = '\0';
                if (take < (size_t)got && truncated) *truncated = 1;
            }
            continue;
        }
        if (!child_done) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) child_done = 1;
        } else if (got == 0) {
            break; /* pipe drained and child reaped */
        }
        if (!child_done && elapsed >= timeout_ms) {
            timed_out = 1;
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            child_done = 1;
        }
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
        elapsed += 10;
        if (child_done && got == 0) break;
        if (elapsed > timeout_ms + 5000) break; /* safety net */
    }
    close(pipefd[0]);
    if (timed_out) return -2;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

int tether_run_shell(const char *command, int timeout_ms,
                     char *out, size_t out_len, int *truncated) {
    const char *argv[4];
    argv[0] = "/bin/sh";
    argv[1] = "-c";
    argv[2] = command;
    argv[3] = NULL;
    return tether_run_argv(argv, timeout_ms, out, out_len, truncated);
}

#endif /* _WIN32 */

/* ---------- machine status ---------- */

void tether_machine_status(const TetherConfig *cfg, char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    out[0] = '\0';
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    GlobalMemoryStatusEx(&ms);
    ULARGE_INTEGER free_bytes, total_bytes;
    char vol[8];
    snprintf(vol, sizeof vol, "%c:\\", cfg->data_dir[0] ? cfg->data_dir[0] : 'C');
    GetDiskFreeSpaceExA(vol, &free_bytes, &total_bytes, NULL);
    unsigned long long up_s = GetTickCount64() / 1000ULL;
    snprintf(out, out_len,
             "os: Windows\n"
             "cpus: %lu\n"
             "memory_total_mb: %llu\n"
             "memory_free_mb: %llu\n"
             "disk_free_gb: %.1f\n"
             "disk_total_gb: %.1f\n"
             "uptime_seconds: %llu\n",
             (unsigned long)si.dwNumberOfProcessors,
             (unsigned long long)(ms.ullTotalPhys / (1024 * 1024)),
             (unsigned long long)(ms.ullAvailPhys / (1024 * 1024)),
             (double)free_bytes.QuadPart / (1024.0 * 1024 * 1024),
             (double)total_bytes.QuadPart / (1024.0 * 1024 * 1024),
             up_s);
#elif defined(__linux__)
    struct utsname un;
    uname(&un);
    struct sysinfo info;
    sysinfo(&info);
    long cpus = get_nprocs();
    struct statvfs vfs;
    double disk_free_gb = -1, disk_total_gb = -1;
    if (statvfs(cfg->data_dir, &vfs) == 0) {
        disk_free_gb = (double)(vfs.f_bavail * (double)vfs.f_frsize) / (1024.0 * 1024 * 1024);
        disk_total_gb = (double)(vfs.f_blocks * (double)vfs.f_frsize) / (1024.0 * 1024 * 1024);
    }
    snprintf(out, out_len,
             "os: %s %s (%s)\n"
             "cpus: %ld\n"
             "memory_total_mb: %ld\n"
             "memory_free_mb: %ld\n"
             "disk_free_gb: %.1f\n"
             "disk_total_gb: %.1f\n"
             "uptime_seconds: %ld\n",
             un.sysname, un.release, un.machine,
             cpus,
             (long)(info.totalram * (unsigned long)info.mem_unit / (1024 * 1024)),
             (long)(info.freeram * (unsigned long)info.mem_unit / (1024 * 1024)),
             disk_free_gb, disk_total_gb,
             (long)info.uptime);
#else
    snprintf(out, out_len, "os: unknown\n");
#endif
}

/* ---------- tail ---------- */

int tether_read_tail(const char *path, int lines, char *out, size_t out_len) {
    if (out_len) out[0] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (lines <= 0) lines = 50;
    /* Read the whole file when small; journal files are append-only and
     * modest in v1. Keep at most the last 1 MiB. */
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    long start = 0;
    const long cap = 1024 * 1024;
    if (size > cap) start = size - cap;
    fseek(f, start, SEEK_SET);
    size_t want = (size_t)(size - start);
    char *buf = (char *)malloc(want + 1);
    if (!buf) { fclose(f); return 0; }
    size_t got = fread(buf, 1, want, f);
    fclose(f);
    buf[got] = '\0';
    /* Walk back `lines` newlines from the end. */
    const char *p = buf + got;
    int seen = 0;
    while (p > buf) {
        p--;
        if (*p == '\n') {
            seen++;
            if (seen > lines) { p++; break; }
        }
    }
    if (p < buf) p = buf;
    size_t n = strlen(p);
    if (n >= out_len) n = out_len - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    free(buf);
    return 1;
}
