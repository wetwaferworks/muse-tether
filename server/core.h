/* core.h - Muse Tether server core: configuration, journal, permissions,
 * process execution, and the kill switch.
 *
 * Design notes:
 * - All owner state lives in one data directory (see tether_data_dir).
 *   Nothing about a specific owner's machine is compiled in.
 * - Every tool call is journaled, allowed or not.
 * - The permission model is ask-first by default. In ask-first mode a
 *   shell command runs only when a grant pattern in grants.txt matches
 *   it; otherwise the request is recorded in permission-requests.log and
 *   the call fails closed. always-allow is the owner's explicit choice.
 * - Kill switch: if a file named tether.stop exists in the data
 *   directory, the server exits before handling the next request.
 */
#ifndef MUSE_TETHER_CORE_H
#define MUSE_TETHER_CORE_H

#include <stddef.h>

#define TETHER_PATH_MAX 1024

typedef enum {
    PERM_ASK_FIRST = 0,
    PERM_ALWAYS_ALLOW = 1
} PermissionMode;

/* Phase 2 config limits (docs/PHASE2.md section 2.3). */
#define TETHER_MAX_ROOTS 8
#define TETHER_MAX_PROFILES 8
#define TETHER_PROFILE_NAME_MAX 64
#define TETHER_MAX_BUILDS 16
#define TETHER_BUILD_NAME_MAX 64
#define TETHER_BUILD_CMD_MAX 512
/* Task system (server/tasks.c): the named driver commands a
 * task_create may dispatch a brief to, task_driver.<name>= in
 * tether.conf, in the build.<name> shape. */
#define TETHER_MAX_TASK_DRIVERS 8
#define TETHER_TASK_DRIVER_NAME_MAX 64
#define TETHER_TASK_DRIVER_CMD_MAX 512
#define TETHER_TOKEN_MAX 128
#define TETHER_DEFAULT_LISTEN_PORT 8737

typedef struct {
    char name[TETHER_BUILD_NAME_MAX];
    char command[TETHER_BUILD_CMD_MAX];
} TetherBuildCmd;

/* One named task driver: the command a task brief is delivered
 * to (oneshot semantics, app/agent.h: the brief on stdin, the
 * reply on stdout, completion at exit). */
typedef struct {
    char name[TETHER_TASK_DRIVER_NAME_MAX];
    char command[TETHER_TASK_DRIVER_CMD_MAX];
} TetherTaskDriver;

/* Phase 4 F-12: one named browser profile: a name and the
 * browser user-data directory that isolates its cookies and
 * site storage from every other profile's. */
typedef struct {
    char name[TETHER_PROFILE_NAME_MAX];
    char user_data_dir[TETHER_PATH_MAX];
} TetherBrowserProfile;

typedef struct {
    char data_dir[TETHER_PATH_MAX];
    char journal_path[TETHER_PATH_MAX];
    char grants_path[TETHER_PATH_MAX];
    char requests_path[TETHER_PATH_MAX];
    /* Short-code pairing (server/pairing.h): the pending
     * request record the app reads, the decision file the app
     * writes, and the paired-credential hashes the listener
     * accepts alongside pairing_token. */
    char pairing_request_path[TETHER_PATH_MAX];
    char pairing_decision_path[TETHER_PATH_MAX];
    char paired_clients_path[TETHER_PATH_MAX];
    char stop_path[TETHER_PATH_MAX];
    char conf_path[TETHER_PATH_MAX];
    /* The Carl allow-all gate (2026-12-23, JD's commission): the
     * state file the local gate action writes. Read fresh on
     * every permission check, like grants.txt, so closing the
     * gate takes effect on the very next call. */
    char carl_gate_path[TETHER_PATH_MAX];
    PermissionMode permission_mode;
    /* Phase 2: file-tool roots (canonicalized at load), the
     * run_build command table, and the tailnet listener settings. */
    char file_roots[TETHER_MAX_ROOTS][TETHER_PATH_MAX];
    int file_root_count;
    /* Phase 4 F-13/F-12/F-11 (server/browser.c): the browser
     * downloads directory (canonicalized at load and appended to
     * file_roots when a slot remains, so the F-05 tools reach it
     * with no new path machinery), the optional browser program,
     * and the named browser profiles. */
    char browser_downloads_root[TETHER_PATH_MAX];
    int browser_downloads_is_root; /* 1 when it joined file_roots */
    char browser_exe[TETHER_PATH_MAX];
    TetherBrowserProfile browser_profiles[TETHER_MAX_PROFILES];
    int browser_profile_count;
    TetherBuildCmd builds[TETHER_MAX_BUILDS];
    int build_count;
    TetherTaskDriver task_drivers[TETHER_MAX_TASK_DRIVERS];
    int task_driver_count;
    int listen_enabled;
    int listen_port;
    char pairing_token[TETHER_TOKEN_MAX];
} TetherConfig;

/* Resolve paths and load tether.conf. Creates the data directory when
 * missing. Returns 1 on success. */
int tether_config_load(TetherConfig *cfg);

/* Path of the data directory into out (no trailing slash). */
void tether_data_dir(char *out, size_t out_len);

/* Append one line to the journal: UTC timestamp, tool, args summary,
 * result summary. Single-line summaries are the caller's job. */
void tether_journal(const TetherConfig *cfg, const char *tool,
                    const char *args_summary, const char *result_summary);

/* 1 when the kill switch file is present. */
int tether_kill_switch_engaged(const TetherConfig *cfg);

/* Permission check for a shell command.
 * Returns 1 when the command may run. In ask-first mode without a
 * matching grant, records the pending request and returns 0. */
int tether_permission_check(const TetherConfig *cfg, const char *command);

/* Permission check for a gate subject arriving from a connection
 * origin ("stdio" or "tailnet"). Identical semantics to
 * tether_permission_check, but the recorded request line carries
 * the origin as a fourth field (docs/PHASE2.md section 2.4):
 *   <ts>\tPENDING\t<origin>\t<subject>\n
 * Legacy three-field lines mean a stdio shell_exec request. */
int tether_permission_check_from(const TetherConfig *cfg,
                                 const char *origin,
                                 const char *subject);

/* ---------- the Carl allow-all gate ----------
 *
 * JD's commission, 2026-12-23: an allow-all gate scoped to Carl
 * research on his own hardware, so a paired Muse can run the
 * Carl campaign (shell, background jobs, file queries) without a
 * per-call approval knock for every command.
 *
 * State: the file carl-gate.txt in the data directory, read fresh
 * on every permission check (the grants.txt discipline), so the
 * gate's state is never cached and closing it is instant.
 * - File absent, unreadable, or its first meaningful line is not
 *   exactly "open": the gate is CLOSED (fail closed).
 * - "open" with no pattern= lines: the gate covers every gated
 *   subject (allow-all proper).
 * - "open" followed by pattern=<grant pattern> lines: the gate
 *   covers only subjects matching one of the patterns (the same
 *   matcher as grants.txt). This is the gate's scope knob; JD
 *   writes the patterns by hand, locally.
 *
 * The gate is opened and closed ONLY by a deliberate local
 * action: tether_carl_gate_set, reached from the server binary's
 * own command line (`tether-server carl-gate open|close`), which
 * requires a local shell on the machine. No tool call can open
 * it: the client side alone can never raise the gate. Local
 * hands always win: the owner can close the gate at any moment
 * (the CLI, or editing the file), and the tether.stop kill
 * switch overrides the gate exactly as it overrides everything.
 *
 * Journaling: opening and closing are journaled by the local
 * action, and every call the gate allows is journaled by the
 * permission check itself (tool name "carl-gate", the subject,
 * the fact of the gate allow), in addition to the dispatcher's
 * own per-call journal line. Allow-all changes approval, never
 * record-keeping. No credential-shaped material is a gate
 * subject, so none is journaled here. */

/* 1 when the Carl gate is currently open (fresh read). */
int tether_carl_gate_open(const TetherConfig *cfg);

/* The local gate action: write the gate state file (preserving
 * any pattern= lines across an open/close cycle) and journal the
 * event. Returns 1 on success. Local callers only: main.c's
 * command-line handler. Never called from a tool. */
int tether_carl_gate_set(TetherConfig *cfg, int open);

/* Human-readable gate state for the gate_status tool and the
 * CLI: permission mode, gate state, pattern count, root count. */
void tether_gate_status_text(const TetherConfig *cfg, char *out,
                             size_t out_len);

/* Canonicalize an existing path (resolves ".", "..", and, on
 * POSIX, symlinks via realpath). Returns 1 on success. */
int tether_canonicalize(const char *path, char *out, size_t out_len);

/* Canonicalize path (the leaf itself may not exist yet: its parent
 * is canonicalized and the leaf re-joined) and verify the result
 * lies inside one of cfg's file_roots (boundary-aware). On success
 * the canonical path is in out and 1 is returned. Fails closed. */
int tether_confine_path(const TetherConfig *cfg, const char *path,
                        char *out, size_t out_len);

/* Run a command through the platform shell, capturing combined
 * stdout/stderr into out (NUL-terminated, capped at out_len-1 bytes).
 * Returns the child exit code, or -1 on spawn failure, or -2 on
 * timeout. *truncated is set when output was cut. */
int tether_run_shell(const char *command, int timeout_ms,
                     char *out, size_t out_len, int *truncated);

/* Run a program directly (no shell) with an argv vector (NULL
 * terminated). Same capture and return contract as tether_run_shell. */
int tether_run_argv(const char *const *argv, int timeout_ms,
                    char *out, size_t out_len, int *truncated);

/* Fill a short human-readable machine summary (OS, CPUs, memory, disk
 * free for the data directory's volume, uptime) as plain text lines. */
void tether_machine_status(const TetherConfig *cfg, char *out, size_t out_len);

/* Read the last `lines` lines of a text file into out. Returns 1 when
 * the file existed. */
int tether_read_tail(const char *path, int lines, char *out, size_t out_len);

/* Current UTC time as "YYYY-MM-DDTHH:MM:SSZ" into out (>= 21 bytes). */
void tether_now_utc(char *out, size_t out_len);

/* Collapse a string to a single line of at most max_len chars (plus
 * NUL), replacing newlines with spaces. For journal summaries. */
void tether_oneline(char *dst, size_t dst_len, const char *src, size_t max_len);

#endif /* MUSE_TETHER_CORE_H */
