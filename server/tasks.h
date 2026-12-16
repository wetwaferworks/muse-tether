/* tasks.h - Muse Tether task system: briefs in plain words
 * become tasks with short codes; the answer and any files are
 * saved with the task; follow-ups attach to the same code.
 *
 * Five tools:
 *   task_create  {brief, driver?, attachment_name?,
 *                 attachment_text?}
 *                subject: 'task_create', or 'task_dispatch
 *                <label>' when a driver label is given
 *   task_list    {state?}              read-only, ungated
 *   task_get     {code}                read-only, ungated
 *   task_reply   {code, text, kind?, attachment_name?,
 *                 attachment_text?}
 *                subject: 'task_reply <code>'
 *   task_close   {code}                subject: 'task_close <code>'
 *
 * Storage is the journal/ledger discipline of bridge/journal.c
 * carried into the server: no database. Under the data
 * directory, tasks/T-0001/ holds task.jsonl (one JSON event per
 * line, UTC timestamp first field: created, message, state,
 * attachment, note) and attachments/ (files saved with the
 * task). Codes are allocated from a monotonic counter persisted
 * in task-counter.txt in the data directory and cross-checked
 * against the codes on disk, so a code is never reused, closed
 * or not, even if the counter file is lost. A task's state is
 * folded from its event log on every read; nothing is cached
 * in memory, so tasks persist across server restarts by
 * construction.
 *
 * States: open, working, answered, closed. Transitions are
 * decided in exactly one place (tether_tasks_transition):
 * a follow-up is allowed in any state but closed and changes
 * nothing; an answer moves open/working/answered to answered;
 * closing moves any state but closed to closed; dispatch
 * moves open to working, and a failed dispatch moves working
 * back to open. A closed task accepts no further events.
 *
 * Dispatch: task_create with a driver label delivers the brief
 * to the named task_driver.<label> command from tether.conf,
 * with the oneshot semantics of app/agent.h (the brief on the
 * driver's stdin, its stdout recorded as the task's answer,
 * completion at exit, a non-zero exit reported honestly and
 * never dressed up as an answer). No configured driver under
 * the label: the task is created as a plain tracked work item
 * and the result says so; nothing is simulated. The dispatch
 * gate is checked before anything is created, and the kill
 * switch is checked again at dispatch time. Session-mode
 * drivers remain the bridge's job (bridge/driver.c); the
 * server dispatcher is oneshot only.
 *
 * Journaling: task text is payload, like file contents. The
 * wiring in tools.c mirrors the fact-line results of create,
 * list, reply, and close, and records task_get as fact + size,
 * exactly as it does for read_file.
 *
 * Wiring: TETHER_TASKS_TOOLS_JSON and tether_tasks_tool_call()
 * are the registration surface, in the console area's shape;
 * tools.c routes and dispatch.c splices the fragment.
 */
#ifndef MUSE_TETHER_TASKS_H
#define MUSE_TETHER_TASKS_H

#include "core.h"
#include "json.h"

#define TETHER_TASK_CODE_MAX 16 /* "T-" plus up to 9 digits + NUL */
#define TETHER_TASK_ATTACH_MAX (512 * 1024) /* one attachment, bytes */

/* Tool-call outcomes from the store layer. */
#define TETHER_TASK_OK 0
#define TETHER_TASK_NOT_FOUND (-1)
#define TETHER_TASK_CLOSED (-2)
#define TETHER_TASK_IO (-3)
#define TETHER_TASK_BAD_ARG (-4)

/* Actions the one transition table decides (see header). */
enum {
    TETHER_TASK_ACT_FOLLOWUP = 1,
    TETHER_TASK_ACT_ANSWER,
    TETHER_TASK_ACT_CLOSE,
    TETHER_TASK_ACT_DISPATCH_BEGIN,
    TETHER_TASK_ACT_DISPATCH_FAIL
};

/* One task, folded from its event log. brief is the created
 * event's brief, collapsed to one line. */
typedef struct {
    char code[TETHER_TASK_CODE_MAX];
    char state[16]; /* open | working | answered | closed */
    char driver[TETHER_TASK_DRIVER_NAME_MAX]; /* "" when none */
    char created[32]; /* ts of the created event */
    char updated[32]; /* ts of the most recent event */
    char brief[256];
    int messages;    /* follow-up + answer events */
    int attachments; /* attachment events */
} TetherTaskInfo;

/* The tools/list fragment for the five task tools: a JSON
 * array (same shape as TETHER_TOOLS_JSON). */
extern const char TETHER_TASKS_TOOLS_JSON[];

/* Registration entry point for the coordinator's tools.c
 * wiring. Returns the number of task tools (5). */
int tether_tasks_register(void);

/* Run one task tool by name. Same contract as
 * tether_tool_call: 0 success, 1 error, -1 when the name is
 * not a task tool. summary receives the one-line journal
 * summary (the gate subject, onelined). */
int tether_tasks_tool_call(TetherConfig *cfg, const char *origin,
                           const char *name, const Json *args,
                           StrBuf *out,
                           char *summary, size_t summary_len);

/* ---------- pure helpers (natively unit-tested) ---------- */

/* A task code is exactly "T-" followed by 1..9 digits with
 * value >= 1 ("T-0001" is the formatted form of 1; the zero
 * padding is part of the shape, and "T-1" parses to the same
 * task). Returns 1 and the value on a well-formed code. */
int tether_tasks_parse_code(const char *text, long *num);

/* Format a code: 1 -> "T-0001"; values past 9999 simply grow
 * more digits. */
void tether_tasks_format_code(long num, char *out, size_t out_len);

/* The one transition table: given a current state and an
 * action, returns 1 and the resulting state in next_out when
 * the transition is legal, 0 when it is not. */
int tether_tasks_transition(const char *state, int action,
                            char *next_out, size_t out_len);

/* Reduce an attachment name to a safe file name: the basename,
 * with every character outside [A-Za-z0-9._-] replaced by '_',
 * leading dots stripped, capped to fit out. Returns 1 when a
 * usable name remains, 0 for an empty or all-dots name. */
int tether_tasks_sanitize_name(const char *name, char *out,
                               size_t out_len);

/* ---------- the store (data_dir based, no cached state) ---- */

/* Allocate the next code and write the created event.
 * driver_label may be NULL or "" (a plain work item). Returns
 * TETHER_TASK_OK and the code, or TETHER_TASK_IO. */
int tether_tasks_create(const char *data_dir, const char *brief,
                        const char *driver_label,
                        const char *origin,
                        char *code_out, size_t code_len);

/* Append a message event: role is "followup" or "answer"
 * (anything else is TETHER_TASK_BAD_ARG). The label names who
 * wrote it (a connection origin, "app", or a driver label).
 * An answer moves the task to answered. */
int tether_tasks_append_message(const char *data_dir,
                                const char *code,
                                const char *role, const char *label,
                                const char *text);

/* Append a state event for a dispatch action
 * (TETHER_TASK_ACT_DISPATCH_BEGIN / _FAIL), with a plain note.
 * Other actions have their own entry points above/below. */
int tether_tasks_append_dispatch_state(const char *data_dir,
                                       const char *code, int action,
                                       const char *note);

/* Append a note event (driver failures, truncation, kill
 * switch skips). Notes never change the state. */
int tether_tasks_append_note(const char *data_dir,
                             const char *code, const char *text);

/* Close a task. Closing a closed task is TETHER_TASK_CLOSED. */
int tether_tasks_close(const char *data_dir, const char *code);

/* Save a text attachment with the task: the bytes land in
 * attachments/ under the sanitized name (an existing file of
 * the same name is replaced) and an attachment event naming
 * the file and its byte count is appended. Text longer than
 * TETHER_TASK_ATTACH_MAX is TETHER_TASK_BAD_ARG. */
int tether_tasks_attach(const char *data_dir, const char *code,
                        const char *name, const char *text);

/* Fold one task's event log into info. When thread_out is
 * non-NULL it also receives the rendered thread (one line per
 * event: "<ts> [<who>] <text>", notes and attachments as fact
 * lines). Returns TETHER_TASK_OK or TETHER_TASK_NOT_FOUND. */
int tether_tasks_load(const char *data_dir, const char *code,
                      TetherTaskInfo *info, StrBuf *thread_out);

/* Render the task's attachment list ("<name> (<n> bytes)" per
 * line) into out and return the count (0 when none). */
int tether_tasks_list_attachments(const char *data_dir,
                                  const char *code, StrBuf *out);

/* Fold every task on disk into infos (up to max), sorted by
 * code ascending. Returns the count stored. */
int tether_tasks_scan(const char *data_dir, TetherTaskInfo *infos,
                      int max);

/* ---------- drivers ---------- */

/* The configured driver for a label, or NULL. */
const TetherTaskDriver *tether_tasks_find_driver(
    const TetherConfig *cfg, const char *label);

/* Run one oneshot driver turn: spawn the command through the
 * platform shell, write input to its stdin, capture combined
 * stdout/stderr into out, capped at TETHER_TASK_ANSWER_CAP
 * bytes (*truncated is set when the driver said more; the
 * excess is drained and counted, never silently kept).
 * Returns 0 when the process ran (its exit code is in
 * *exit_code), -1 on spawn failure, -2 on timeout (the
 * process is terminated). */
#define TETHER_TASK_ANSWER_CAP (256 * 1024)
int tether_tasks_run_driver(const char *command, const char *input,
                            int timeout_ms, StrBuf *out,
                            int *exit_code, int *truncated);

/* ---------- bench-test hook ---------- */

/* Override the dispatch timeout (milliseconds) so the bench
 * tests can watch a driver time out without waiting out the
 * product default. 0 restores the default. */
void tether_tasks_set_dispatch_timeout_ms(long long ms);

#endif /* MUSE_TETHER_TASKS_H */
