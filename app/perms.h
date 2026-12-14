/* perms.h - Muse Tether app: the permissions UI model (Area E).
 *
 * Normative source: docs/BUILD-OUT.md section 10. This module is the
 * model behind the prompt surface; main.c renders what it exposes
 * (prompt cards in Chat, a badge on the rail) and routes clicks back
 * here. The module is platform-neutral C (stdio only, plus the
 * server core's tether_data_dir / tether_now_utc / tether_oneline,
 * already linked into the app), so its parsing and grants-file
 * logic are natively unit-tested on the bench (tests/test_perms.c).
 * It deliberately does NOT include windows.h or tether.h: re-issuing
 * a call goes through a callback main.c supplies, whose body is the
 * one call to tether_call_shell (see docs/integration-e.md).
 *
 * The server's behavior, verified against server/core.c, rules this
 * design:
 *
 * - Grants matcher (grants_match / pattern_matches in core.c): a
 *   grants.txt line has only its CR/LF stripped; leading spaces and
 *   tabs are skipped; a line whose first non-space character is '#'
 *   is a comment; anything else is a pattern matched literally
 *   (exact, or prefix when the pattern's last character is '*').
 *   There is NO trailing-whitespace tolerance and NO inline comment:
 *   "cmd # note" is a pattern for the literal text "cmd # note",
 *   and "cmd " (trailing space) matches only a command with that
 *   trailing space. Consequences implemented here:
 *     * allow-once transient lines are remembered in a companion
 *       file (grants-transient.txt), never with a suffix comment;
 *     * a recorded command starting with '#' or with a space/tab
 *       can never be granted exactly (the matcher would read it as
 *       a comment / a trimmed pattern), and a recorded command
 *       ending in '*' would be read as a PREFIX pattern, broader
 *       than exact. perms_command_grantable refuses all three,
 *       fail-closed, instead of writing a grant that does not mean
 *       what the card says.
 *
 * - Request recording (tether_permission_check in core.c): a refused
 *   command is appended to permission-requests.log as
 *       <UTC timestamp>\tPENDING\t<recorded command>\n
 *   where the recorded command is the original collapsed onto one
 *   line (newlines, carriage returns and tabs become spaces) and
 *   truncated to 511 characters (tether_oneline with a 512-byte
 *   buffer). The original is NOT always recoverable. The prompt
 *   surface therefore always presents the command as the recorded
 *   form, and flags a 511-character recorded command as probably
 *   truncated (perms_format_prompt).
 *
 * - Phase 2 (docs/PHASE2.md sections 2.4 and 5): refusals from the
 *   generalized gate (tether_permission_check_from in core.c) are
 *   recorded with the connection's origin as a fourth field:
 *       <UTC timestamp>\tPENDING\t<origin>\t<subject>\n
 *   where the subject is the string grants match against (the
 *   command itself for shell_exec; "list_dir <path>",
 *   "write_file <path> (<n> bytes)", "capture_screen", ...). The
 *   subject gets the same one-line collapse and 511 cap. In an
 *   MtPermEntry the subject rides in the existing `command` field,
 *   so every grant path below operates on subjects exactly as it
 *   operated on commands; `origin` and `tool_class` are additive.
 *
 * - tether.conf: the server accepts exactly the values "ask-first"
 *   and "always-allow" for permission_mode (anything else is
 *   ignored and the mode stays ask-first). perms_set_mode writes
 *   exactly those strings and nothing else. Note the server also
 *   honors the MUSE_TETHER_PERMISSION_MODE environment override at
 *   load time; that is the server's documented test hook and is
 *   outside this module.
 *
 * Files this module owns in the data directory:
 *   permission-requests.log  read-only here (the server writes it)
 *   grants.txt               appended to / lines removed (the
 *                            server's file; only exact lines this
 *                            module appended are ever removed)
 *   grants-transient.txt     companion file: one line per transient
 *                            allow-once grant line, exactly equal
 *                            to the line appended to grants.txt
 *   perms-resolved.txt       app-side state only: the full log line
 *                            of every entry resolved by allow-once,
 *                            allow-forever, or deny, one per line,
 *                            so resolved entries stop nagging across
 *                            restarts. The server never reads it.
 *   tether.conf              permission_mode only, server semantics
 *   tether.stop              created by the kill switch; removing
 *                            it is manual by design (no API here
 *                            removes it, deliberately)
 *   app.journal              allow-once, deny, mode changes, kill
 *                            switch, and sweeps are journaled with
 *                            the "perms" tag, in update.c's format
 *
 * Safety invariants: ask-first fails closed; grants are the only
 * allow path; allow-once writes the smallest grant that exists (one
 * exact-match line for one recorded command) and removes it when
 * the re-issued call finishes; nothing here ever broadens a grant
 * silently, and the mode is never changed without a journal entry.
 */
#ifndef MUSE_TETHER_PERMS_H
#define MUSE_TETHER_PERMS_H

#include <stddef.h>

/* The server records a command in a 512-byte buffer: at most 511
 * characters survive. A recorded command of exactly this length was
 * probably truncated. */
#define PERMS_RECORDED_CMD_MAX 511
#define PERMS_CMD_BUF 512
#define PERMS_TS_BUF 32
#define PERMS_ORIGIN_BUF 32
#define PERMS_CLASS_BUF 32
/* Full log line: timestamp + TAB + "PENDING" + TAB + command
 * (legacy three-field form), or timestamp + TAB + "PENDING" +
 * TAB + origin + TAB + subject (the Phase 2 four-field form,
 * docs/PHASE2.md section 2.4). The buffer covers the longer one. */
#define PERMS_KEY_BUF (PERMS_TS_BUF + 1 + 7 + 1 + PERMS_ORIGIN_BUF + 1 + \
                       PERMS_CMD_BUF)
#define PERMS_MAX_PENDING 128
/* Buffer main.c should hand perms_format_prompt. */
#define PERMS_PROMPT_BUF 2048

#define PERMS_MODE_ASK_FIRST "ask-first"
#define PERMS_MODE_ALWAYS_ALLOW "always-allow"

typedef struct {
    char timestamp[PERMS_TS_BUF]; /* UTC, as recorded by the server */
    char command[PERMS_CMD_BUF];   /* the recorded command (see above);
                                    * for a four-field line this is the
                                    * gate SUBJECT, exactly as the
                                    * legacy field carries the command:
                                    * grants match against it, and the
                                    * allow paths operate on it */
    char key[PERMS_KEY_BUF];       /* the full log line, no newline:
                                    * the entry's identity */
    int possibly_truncated;        /* 1 when the recorded command is
                                    * exactly PERMS_RECORDED_CMD_MAX
                                    * characters long */
    char origin[PERMS_ORIGIN_BUF]; /* the connection the call arrived
                                    * on: "stdio" or "tailnet". Legacy
                                    * three-field lines are "stdio". */
    char tool_class[PERMS_CLASS_BUF]; /* the gated tool class derived
                                    * from the subject: one of
                                    * list_dir, read_file, write_file,
                                    * run_build, capture_screen,
                                    * shell_exec, or (Phase 4, F-09 /
                                    * F-10) list_windows,
                                    * list_processes, process_start,
                                    * process_focus, process_stop,
                                    * clipboard_read, clipboard_write,
                                    * or (Phase 4, F-01) mouse_move,
                                    * mouse_click, mouse_scroll,
                                    * key_press, type_text.
                                    * Legacy lines are
                                    * shell_exec; a four-field subject
                                    * whose first token is none of the
                                    * known tools is shell_exec (a
                                    * tailnet shell command carries no
                                    * prefix). */
} MtPermEntry;

/* Re-issue callback: main.c supplies a body that calls
 * tether_call_shell(command_utf8). Returns 0 when the call is in
 * flight, nonzero when it could not start (not connected, or
 * another call is running). */
typedef int (*MtPermsReissueFn)(const char *command_utf8, void *ctx);

/* ---------- parsing (pure; natively tested) ---------- */

/* Parse one permission-requests.log line (with or without its
 * trailing newline). Returns 1 and fills *out for a well-formed
 * line, 0 for anything else. Both recorded forms are accepted
 * (docs/PHASE2.md sections 2.4 and 5):
 *   legacy:  "<ts>\tPENDING\t<command>"
 *            origin "stdio", class shell_exec, command = the command
 *   Phase 2: "<ts>\tPENDING\t<origin>\t<subject>"
 *            command = the subject; class derived from the
 *            subject's first token (see MtPermEntry.tool_class).
 * Pure: no file or global state. */
int perms_parse_line(const char *line, MtPermEntry *out);

/* Build the prompt-card text for an entry into out. The text names
 * the tool, its class, and the recorded argument summary (the
 * subject). For write_file the subject's path and byte count are
 * stated as such; for capture_screen the text states a screenshot
 * was requested and by which connection (the entry's origin); for
 * a tailnet-origin entry of any class it states the call arrived
 * over the tailnet. The Phase 4 classes get their own lines the
 * same way: the windows/process list requests name the requesting
 * connection, the process actions say what would happen and that
 * the subject names the path or process id, clipboard_read says a
 * clipboard read was requested, and clipboard_write states the
 * byte count recorded in its subject when it has the recorded
 * " (<n> bytes)" shape. The F-01 input classes get their own lines
 * the same way: the mouse classes state what would happen and that
 * the subject is the bare tool name (coordinates and amounts ride
 * the server's journal summary, not the subject), key_press states
 * the subject names a chord of named keys, and type_text states
 * the character count recorded in its " (<n> chars)" subject and
 * that the typed content itself is never recorded anywhere. The text also states plainly that the subject
 * is shown as recorded (collapsed to one line, capped at 511
 * characters) and, when the entry is at the cap, that it was
 * probably truncated. */
void perms_format_prompt(const MtPermEntry *entry, char *out, size_t out_len);

/* Extract the "listener: ..." line's value from machine_status
 * result text (docs/PHASE2.md sections 4 and 5). Returns 1 and
 * copies the value (the text after "listener:", trimmed) into out
 * when a listener line with a non-empty value is present, 0 when
 * absent, so the app shows nothing about the listener rather than
 * guessing (an older server sends no such line). Pure: no file or
 * global state. */
int perms_parse_listener_line(const char *machine_status_text,
                              char *out, size_t out_len);

/* 1 when a recorded command can be granted exactly by a grants.txt
 * line, 0 when not (leading '#' or whitespace, or a trailing '*',
 * per the matcher rules above). When 0 and why is given, *why
 * receives a plain-language reason for the card / journal. */
int perms_command_grantable(const char *command, char *why, size_t why_len);

/* 1 when pattern may be appended to grants.txt as an allow-forever
 * pattern: non-empty, single line, and any '*' is the final
 * character only (the server's prefix form). 0 otherwise, with a
 * plain-language reason in *why when given. */
int perms_pattern_valid(const char *pattern, char *why, size_t why_len);

/* ---------- lifecycle and polling ---------- */

/* Resolve the data-directory paths (via the server's own
 * tether_data_dir), sweep this module's transient allow-once lines
 * left in grants.txt by a previous run that died mid-flow, load the
 * resolved set, and reset the pending list. Returns 1 on success.
 * Call once at startup (before Connect) and again after a
 * reconnect if the data directory could have changed. */
int perms_init(void);

/* The startup sweep, exposed for tests and for main.c to call on
 * Connect as well: for each line recorded in grants-transient.txt,
 * remove one (the last) exactly-equal line from grants.txt, then
 * remove the companion file. A pre-existing identical permanent
 * grant survives: only as many occurrences as the companion file
 * records are removed, from the end, where allow-once appended.
 * Returns the number of transient lines swept. */
int perms_sweep_transient(void);

/* Re-read permission-requests.log and add every entry that is
 * neither already pending nor recorded as resolved to the pending
 * list. Returns the number of NEW entries added (0 when the file is
 * missing). Call on Connect and on the poll timer while connected
 * (see docs/integration-e.md for timing). */
int perms_poll(void);

/* The rail badge count: entries pending and unresolved. */
int perms_pending_count(void);

/* Pending entry by index (0 .. perms_pending_count()-1), in log
 * order, or NULL out of range. The pointer is invalidated by the
 * next perms_poll / action call; copy it before acting. */
const MtPermEntry *perms_pending_at(int index);

/* Full path of a file in the data directory (for main.c's status
 * messages, e.g. naming tether.stop after the kill switch). */
void perms_data_path(char *out, size_t out_len, const char *name);

/* ---------- actions ---------- */

/* Allow once, step 1: verify the command is exactly grantable,
 * record the line in grants-transient.txt FIRST (so a crash after
 * the grants append is still swept on startup), append the exact
 * recorded command as a one-line exact-match pattern to grants.txt,
 * journal the allow-once in app.journal, then re-issue the recorded
 * command through the callback. Returns 1 when the call is in
 * flight. On any failure nothing broader is written, any partial
 * transient state is rolled back, the failure is journaled, and 0
 * is returned; the entry stays pending.
 *
 * The grant line stays in place until perms_allow_once_finish:
 * the tether client is asynchronous, so removing the line the
 * instant the call starts could beat the server's permission check
 * and the re-issued call would be refused again. The grant that
 * waits is still the smallest one that exists (one literal
 * command), and the startup sweep bounds it if the process dies. */
int perms_allow_once_begin(const MtPermEntry *entry,
                           MtPermsReissueFn reissue, void *ctx);

/* Allow once, step 2: the re-issued call has finished (its result
 * arrived, or the connection dropped). Remove the transient line
 * from grants.txt and from the companion file, mark the entry
 * resolved, and journal the completion. Idempotent; returns 1 when
 * a transient line was removed. Main.c calls this on
 * WM_TETHER_RESULT for the re-issued shell_exec, on
 * WM_TETHER_GONE, and before Disconnect completes. */
int perms_allow_once_finish(const MtPermEntry *entry);

/* 1 while an allow-once grant is waiting for its call to finish. */
int perms_allow_once_in_flight(void);

/* Allow once WITHOUT re-issuing (docs/PHASE2.md section 5), for
 * every case the app did not originate and cannot re-issue: the
 * new tool classes (for write_file the app never sees the content)
 * and any tailnet-origin call (the caller is remote). Writes the
 * transient exact-subject grant + companion record exactly as
 * perms_allow_once_begin does (companion first, grantability
 * checked on the subject exactly as on a command, fail closed with
 * the reason journaled), marks the entry resolved, and journals
 * plainly: granted once, the caller may retry now. It does NOT
 * re-issue anything and does NOT enter the begin/finish in-flight
 * state: the transient line stays in grants.txt until the existing
 * sweep paths remove it (the startup sweep at the latest), which
 * is what leaves the caller's retry able to pass the gate.
 * Returns 1 when the grant was written. */
int perms_allow_once_grant(const MtPermEntry *entry);

/* Allow forever: append the user-confirmed pattern (validated by
 * perms_pattern_valid) to grants.txt, journal it, and mark the
 * entry resolved. Permanent: nothing here ever removes it.
 * Returns 1 on success. */
int perms_allow_forever(const MtPermEntry *entry, const char *pattern);

/* Allow forever, one click (face pass, 2026-12-14): the grant
 * written with the entry's own recorded subject as the pattern,
 * in a single act. This is exactly the pattern the old
 * arm-and-Enter flow prefilled and wrote when the owner edited
 * nothing; the two-step version read as a dead button from the
 * owner's seat (the click itself wrote nothing and only filled
 * the chat input box, awaiting an Enter the owner had no reason
 * to know about: JD's live report, 2026-12-14). Broader
 * patterns (a trailing * prefix) remain available by editing
 * grants.txt directly; the gate reads the same file either
 * way. Same validation, journaling, and resolved marking as
 * perms_allow_forever. Returns 1 on success. */
int perms_allow_forever_default(const MtPermEntry *entry);

/* What completing an allow-forever grant means for the pending
 * call (workstation-readiness Defect 2: the button's flow must
 * finish the owner's request, not only write the grant). A stdio
 * shell_exec is the app's own call: main.c re-issues it at once
 * under the new permanent grant, as Allow once does (without the
 * transient grant, so no allow-once finish hook applies). Every
 * other class, and any tailnet-origin call, belongs to a caller
 * the app cannot re-issue for (for write_file it never sees the
 * content; a tailnet caller is remote): the caller retries under
 * the grant. Pure: a function of the entry only. */
typedef enum {
    PERMS_FOREVER_CALLER_RETRY = 0,
    PERMS_FOREVER_REISSUE
} MtPermsForeverPlan;
MtPermsForeverPlan perms_forever_plan(const MtPermEntry *entry);

/* The outcome line for a grant the app cannot re-drive (the
 * caller-retry cases above, and allow-once grants of the same
 * shape): composes, into out, the plain statement of what the
 * click did and what happens next for the waiting call. The
 * wording is held to what the mechanism actually does, because
 * the owner's Dec 14 report ("the buttons don't do anything")
 * was, for these calls, a feedback failure as much as anything:
 * the grant landed silently and only the caller's NEXT try
 * could show it. The line therefore states that nothing was
 * re-run from here and why, that the grant covers the caller's
 * next try of this same call, and, for a one-time grant
 * (forever == 0), that the grant is cleared when the app
 * restarts so a later retry asks again. The subject is placed
 * last so a maximum-length subject truncates itself, never the
 * explanation. Pure: a function of the entry only. */
void perms_grant_outcome(const MtPermEntry *entry, int forever,
                         char *out, size_t out_len);

/* Deny: write NOTHING to grants.txt; the refusal stands. The entry
 * is remembered as resolved in app-side state only
 * (perms-resolved.txt) so it stops nagging, and the denial is
 * journaled. Returns 1 on success. */
int perms_deny(const MtPermEntry *entry);

/* ---------- mode switch ---------- */

/* Read permission_mode from tether.conf with the server's own
 * semantics into out: exactly PERMS_MODE_ASK_FIRST or
 * PERMS_MODE_ALWAYS_ALLOW. Defaults to ask-first when the file or
 * key is missing or the value is anything else (the server's
 * fail-closed default). Returns 1 when a recognized value was read
 * from the file, 0 when the default applies. */
int perms_get_mode(char *out, size_t out_len);

/* Write permission_mode in tether.conf. mode must be exactly
 * PERMS_MODE_ASK_FIRST or PERMS_MODE_ALWAYS_ALLOW; anything else
 * writes nothing and returns 0. All other lines of tether.conf
 * (comments and unknown keys included) are preserved verbatim; a
 * missing file is created with the server's own starter text. The
 * change is journaled in app.journal: the mode is never changed
 * silently. The change takes effect on the server's next start
 * (next Connect); telling the user that, or reconnecting when
 * idle, is main.c's part (docs/integration-e.md). */
int perms_set_mode(const char *mode);

/* ---------- kill switch ---------- */

/* Create tether.stop in the data directory (with a timestamped
 * note inside; the server checks existence only) and journal it.
 * The server exits before handling its next request. Returns 1
 * when the stop file is in place. There is deliberately no
 * counterpart that removes it: removing tether.stop stays a
 * manual, documented act, so the switch is deliberate in both
 * directions. */
int perms_engage_kill_switch(void);

#endif /* MUSE_TETHER_PERMS_H */
