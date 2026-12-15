/* console.h - Muse Tether console tools (Operator's Toolkit
 * wave, December 2026): persistent shell sessions and background
 * jobs for the remote operator.
 *
 * Nine tools:
 *   shell_open     {cwd?}              subject: shell_open [cwd]
 *   shell_write    {session, text}     subject: the text itself
 *   shell_read     {session}           subject: shell_read <id>
 *   shell_close    {session}           subject: shell_close <id>
 *   shell_sessions {}                  subject: shell_sessions
 *   job_start      {command, cwd?}     subject: the command itself
 *   job_status     {job}               subject: job_status <id>
 *   job_output     {job}               subject: job_output <id>
 *   job_kill       {job}               subject: job_kill <id>
 *
 * A session is one living shell process (cmd.exe on Windows,
 * /bin/sh on POSIX): directory and environment persist across
 * calls because nothing is restarted between them. A job is one
 * command run to completion in the background: start it, poll
 * job_status, collect with job_output. Long builds and
 * benchmarks ride jobs; interactive work rides sessions.
 *
 * Discipline, matching the house rules the other areas keep:
 * - Every call passes the ask-first gate before any platform
 *   code runs (the systools/filetools shape: build the subject,
 *   confine, check the gate, then act). shell_write and
 *   job_start carry the command text as the subject, exactly as
 *   shell_exec does, so the owner's existing grant patterns and
 *   the app's Allow cards read the same as they do for
 *   shell_exec.
 * - An optional cwd is confined to the configured file roots
 *   through tether_confine_path, the file tools' own check, and
 *   is refused before the gate when it falls outside (nothing is
 *   recorded for a confinement refusal). With no cwd, a session
 *   or job starts in the server's working directory, as
 *   shell_exec does.
 * - Sessions and jobs belong to the connection origin that
 *   opened them ("stdio" / "tailnet"). Another origin can see
 *   that they exist (shell_sessions lists id, origin, age) but
 *   cannot read, write, close, or kill them.
 * - The kill switch (tether.stop) terminates every session and
 *   job: each console call re-checks it, and the integration
 *   wiring calls tether_console_stop_all() from dispatch's
 *   kill-switch branch so termination does not wait for a
 *   console call. Independently of that, every console child is
 *   born into a kill-on-close job object on Windows (and under
 *   PR_SET_PDEATHSIG on Linux), so a server exit takes its
 *   shells and jobs with it.
 * - Output is buffered per session/job in a 256 KiB ring (the
 *   run_build kept-output cap). Overflow drops the OLDEST bytes
 *   and counts them; the next drain reports the drop in a marker
 *   line. Nothing is ever dropped silently. A single drain
 *   returns at most 64 KiB (the shell_exec cap) and says so when
 *   more remains buffered.
 * - Caps: 8 live sessions, 16 job records. A finished job's
 *   record (and its buffered output) is kept until job_start
 *   needs the slot, when the oldest finished job is reaped; a
 *   job_start with every slot held by a running job is refused
 *   plainly. Idle sessions expire after 30 minutes without a
 *   call touching them (open/write/read refresh the clock).
 *
 * Journaling: console result text can carry command output, so
 * the wiring journals fact + size for the content-bearing tools
 * (shell_read, job_output), exactly as tools.c does for
 * shell_exec, and mirrors the fact-line results of the rest.
 * The argument summaries are the gate subjects, as elsewhere.
 *
 * Wiring: this file deliberately does NOT edit server/tools.c
 * or server/dispatch.c. TETHER_CONSOLE_TOOLS_JSON and
 * tether_console_tool_call() are the registration surface;
 * docs/integration-console.md carries the exact wiring. */
#ifndef MUSE_TETHER_CONSOLE_H
#define MUSE_TETHER_CONSOLE_H

#include "core.h"
#include "json.h"

/* Caps and limits (see the header comment for the reasoning). */
#define TETHER_CONSOLE_MAX_SESSIONS 8
#define TETHER_CONSOLE_MAX_JOBS 16
#define TETHER_CONSOLE_RING_CAP (256 * 1024)
#define TETHER_CONSOLE_READ_CAP (64 * 1024)
#define TETHER_CONSOLE_WRITE_CAP 8192
#define TETHER_CONSOLE_IDLE_TIMEOUT_MS 1800000 /* 30 minutes */

/* The tools/list fragment for the nine console tools, as a
 * literal so the bench harness (tests/console_harness.c) can
 * serve the exact same text as its TETHER_TOOLS_JSON without a
 * second copy (the input.h pattern). */
#define TETHER_CONSOLE_TOOLS_JSON_LITERAL \
    "[" \
    "{\"name\":\"shell_open\"," \
    "\"description\":\"Open a persistent shell session on this machine (cmd.exe on Windows, /bin/sh on POSIX) and return its session id. The shell is one living process: working directory and environment persist across shell_write calls. An optional cwd is confined to the configured file roots; without one the session starts in the server's working directory. Governed by the permission model (gate subject 'shell_open' or 'shell_open <cwd>'). At most 8 live sessions; idle sessions expire after 30 minutes.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"cwd\":{\"type\":\"string\",\"description\":\"Optional starting directory, inside a configured file root.\"}" \
    "}}}," \
    "{\"name\":\"shell_write\"," \
    "\"description\":\"Send one line of input to a persistent shell session opened by this connection origin (a trailing newline is added when missing). The text is the gate subject, exactly as a shell_exec command is, so grants and Allow cards read the same. Governed by the permission model. Max 8192 bytes per call.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"session\":{\"type\":\"string\",\"description\":\"Session id from shell_open, e.g. 's1'.\"}," \
    "\"text\":{\"type\":\"string\",\"description\":\"The line to send to the shell.\"}" \
    "},\"required\":[\"session\",\"text\"]}}," \
    "{\"name\":\"shell_read\"," \
    "\"description\":\"Drain pending output from a persistent shell session opened by this connection origin: returns up to 64 KiB, says when more remains buffered, and reports with a marker line any older output the 256 KiB buffer had to drop. Governed by the permission model (gate subject 'shell_read <id>').\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"session\":{\"type\":\"string\",\"description\":\"Session id from shell_open, e.g. 's1'.\"}" \
    "},\"required\":[\"session\"]}}," \
    "{\"name\":\"shell_close\"," \
    "\"description\":\"Close a persistent shell session opened by this connection origin, terminating its shell process. Governed by the permission model (gate subject 'shell_close <id>').\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"session\":{\"type\":\"string\",\"description\":\"Session id from shell_open, e.g. 's1'.\"}" \
    "},\"required\":[\"session\"]}}," \
    "{\"name\":\"shell_sessions\"," \
    "\"description\":\"List the live shell sessions: id, owning connection origin, age, idle time, state, and starting directory. Sessions are private to the origin that opened them; the list shows every origin's sessions as metadata only. Governed by the permission model (gate subject 'shell_sessions').\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}," \
    "{\"name\":\"job_start\"," \
    "\"description\":\"Start a command as a background job on this machine and return its job id immediately; poll job_status and collect output with job_output. This is how long builds and benchmarks run. The command is the gate subject, exactly as a shell_exec command is. An optional cwd is confined to the configured file roots. At most 16 job records; the oldest finished job is reaped when a new start needs its slot.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"command\":{\"type\":\"string\",\"description\":\"The command line to run.\"}," \
    "\"cwd\":{\"type\":\"string\",\"description\":\"Optional working directory, inside a configured file root.\"}" \
    "},\"required\":[\"command\"]}}," \
    "{\"name\":\"job_status\"," \
    "\"description\":\"Report a background job's state: running or exited (with exit code), age, buffered and dropped output byte counts, and its command. Governed by the permission model (gate subject 'job_status <id>'). Jobs are private to the origin that started them.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"job\":{\"type\":\"string\",\"description\":\"Job id from job_start, e.g. 'j1'.\"}" \
    "},\"required\":[\"job\"]}}," \
    "{\"name\":\"job_output\"," \
    "\"description\":\"Drain a background job's buffered output: up to 64 KiB per call, a marker when more remains, and a marker line reporting any older output the 256 KiB buffer dropped. Governed by the permission model (gate subject 'job_output <id>').\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"job\":{\"type\":\"string\",\"description\":\"Job id from job_start, e.g. 'j1'.\"}" \
    "},\"required\":[\"job\"]}}," \
    "{\"name\":\"job_kill\"," \
    "\"description\":\"Terminate a running background job started by this connection origin. A job that already exited is reported as such, with its exit code. Governed by the permission model (gate subject 'job_kill <id>').\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"job\":{\"type\":\"string\",\"description\":\"Job id from job_start, e.g. 'j1'.\"}" \
    "},\"required\":[\"job\"]}}" \
    "]"

/* The tools/list fragment for the nine console tools: a JSON
 * array (same shape as TETHER_TOOLS_JSON). */
extern const char TETHER_CONSOLE_TOOLS_JSON[];

/* Registration entry point for the coordinator's tools.c
 * wiring. Returns the number of console tools (9). */
int tether_console_register(void);

/* Run one console tool by name. Same contract as
 * tether_tool_call: 0 success, 1 error, -1 when the name is not
 * a console tool. summary receives the one-line journal summary
 * (the gate subject, onelined). */
int tether_console_tool_call(TetherConfig *cfg, const char *origin,
                             const char *name, const Json *args,
                             StrBuf *out,
                             char *summary, size_t summary_len);

/* Terminate every session and job and free their slots. Called
 * by the wiring when the kill switch engages, and safe to call
 * at any time (idempotent). */
void tether_console_stop_all(void);

/* ---------- pure helpers (natively unit-tested) ---------- */

/* A bounded byte ring for one session/job's output. Overflow
 * drops the oldest bytes and counts them in dropped_total;
 * dropped_pending accumulates drops not yet reported by a
 * drain (tether_console_ring_take_dropped reads and clears
 * it, and the tool layer turns it into the marker line). */
typedef struct {
    char *data;
    size_t cap;
    size_t head; /* offset of the oldest held byte */
    size_t len;  /* bytes held */
    unsigned long long dropped_total;
    unsigned long long dropped_pending;
} TetherConsoleRing;

void tether_console_ring_init(TetherConsoleRing *ring, size_t cap);
void tether_console_ring_free(TetherConsoleRing *ring);
void tether_console_ring_push(TetherConsoleRing *ring,
                              const char *bytes, size_t n);
/* Copy up to dst_cap oldest bytes into dst and remove them.
 * Returns the byte count copied. */
size_t tether_console_ring_drain(TetherConsoleRing *ring,
                                 char *dst, size_t dst_cap);
unsigned long long tether_console_ring_take_dropped(
    TetherConsoleRing *ring);

/* Parse a session/job id: "s3" -> is_job 0, num 3; "j12" ->
 * is_job 1, num 12. Returns 1 on a well-formed id, 0 else.
 * Well-formed is exactly [sj] followed by 1..9 digits, no
 * leading zero, value >= 1. */
int tether_console_parse_id(const char *text, int *is_job, long *num);

/* ---------- bench-test hooks (the browser-takeover pattern) -- */

/* Reset all console state, terminating anything live. For the
 * bench tests; product code has one state per server process. */
void tether_console_reset_state(void);

/* Override the idle-session timeout (milliseconds) so the
 * bench tests can watch a session expire without waiting
 * 30 minutes. 0 restores the default. */
void tether_console_set_idle_timeout_ms(long long ms);

#endif /* MUSE_TETHER_CONSOLE_H */
