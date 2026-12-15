# Muse Tether: The Console Tools (Operator's Toolkit)

Status: landed on branch `crew/console`, December 14, 2026.
Crew charter honored: `server/tools.c`, `server/dispatch.c`,
`server/systools.c`, `server/filetools.c`, and all of `app/`
untouched; the wiring below is the coordinator's to apply.
Authorization of record: JD, Mon Dec 14, 2026, evening (the
Operator's Toolkit direction): the tools the remote operator
wants at her fingertips on his workstation — persistent shell
access and background jobs among them — implemented by crews
under the existing gates.

## What landed

- `server/console.h` / `server/console.c`: nine tools in the
  browser crew's registration pattern:
  `tether_console_register()` (returns 9),
  `TETHER_CONSOLE_TOOLS_JSON` (single-sourced through the
  `TETHER_CONSOLE_TOOLS_JSON_LITERAL` macro, the input.h
  pattern), and `tether_console_tool_call()` with the
  `tether_browser_tool_call` contract (0 success, 1 error,
  -1 not a console tool).

  Sessions (one living shell process each; cmd.exe on
  Windows, /bin/sh on POSIX — directory and environment
  persist across calls because nothing restarts):

  - `shell_open {cwd?}`: subject `shell_open` or
    `shell_open <canonical cwd>`. Returns the session id.
  - `shell_write {session, text}`: subject is **the text
    itself**, exactly as shell_exec's subject is the command.
    One call sends one line (a trailing newline is completed
    when missing; CRLF on Windows). 8192-byte per-call cap.
  - `shell_read {session}`: subject `shell_read <id>`.
    Drains up to 64 KiB, with the truncation note when more
    remains and the dropped-bytes marker when the ring had
    to drop (below).
  - `shell_close {session}`: subject `shell_close <id>`.
    Terminates the shell if it is still running.
  - `shell_sessions {}`: subject `shell_sessions`. Lists
    every live session's id, owning origin, age, idle time,
    state, and starting directory.

  Jobs (one command run to completion in the background —
  what long builds and benchmarks ride):

  - `job_start {command, cwd?}`: subject is **the command
    itself**, as shell_exec's is. Returns the job id at once.
  - `job_status {job}`: subject `job_status <id>`. State,
    exit code when exited, age, buffered/dropped counts,
    the command.
  - `job_output {job}`: subject `job_output <id>`. The
    drain, same shape as shell_read's.
  - `job_kill {job}`: subject `job_kill <id>`. Killing an
    already-exited job succeeds and says so.

- Tests: `tests/test_console.c` (unit, 63 checks),
  `tests/console_harness.c` (the input_harness pattern: the
  real dispatch.c, gate, and journal, with the console
  fragment as the base tool list), and
  `tests/smoke-console.sh` (32 checks over stdio against the
  harness). Wiring them into `tests/build-check.sh` is part
  of the wiring below; until then they build and run
  standalone (exact commands in the proof section).

## The discipline, and where it lives

- **Gate first.** Every tool builds its subject, confines
  (when a cwd is given), checks `tether_permission_check_from`,
  and only then touches the OS — the systools/filetools
  order. A malformed or wrong-kind id is refused before the
  gate and records nothing (the browser crew's invalid-URL
  order). Grant matching is core's own: an exact subject, or
  a trailing-`*` prefix pattern — so `shell_read *` is the
  owner's forever-grant for drains, and a `shell_write` line
  is granted (or not) exactly as a shell_exec command is.
- **Confinement.** An optional `cwd` goes through
  `tether_confine_path` against the configured file roots,
  before the gate, with filetools-shaped refusal text. No
  cwd means the server's working directory, as shell_exec.
- **Ownership.** A record answers only to the origin that
  opened it. Another origin sees sessions exist (the list is
  metadata: id, origin, age) but read/write/close/kill are
  refused with the ownership text.
- **Kill switch.** `tether_console_tool_call` re-checks
  `tether_kill_switch_engaged` and terminates everything
  before refusing; the wiring adds the same call to
  dispatch's kill-switch branch so termination does not wait
  for a console call. Independently of both, every console
  child is born into a **kill-on-close job object** on
  Windows (created suspended, assigned, then resumed — so
  nothing it spawns escapes the job) and under
  **PR_SET_PDEATHSIG** on Linux, in its own session so kills
  reach the whole process group: a server exit, clean or
  crashed, takes its shells and jobs with it.
- **Journaling.** Console result text can carry command
  output, so the wiring journals **fact + size** for
  `shell_read` and `job_output` (the shell_exec treatment in
  tools.c) and mirrors the designed fact lines of the other
  seven. Argument summaries are the gate subjects. The smoke
  proves the rule with markers assembled at run time
  (`echo sess-$(printf %s QR)` prints `sess-QR`, a string
  that appears in no command text): the printed output is in
  the results and never in the journal.
- **No delete.** There is no file operation here at all;
  shell_close and job_kill end processes the operator
  started, nothing else.

## Caps and timeouts (chosen, with reasons)

| Limit | Value | Reason |
| --- | --- | --- |
| Live sessions | 8 | Interactive shells are attended, heavyweight things; one operator does not need more, and each holds a process and a 256 KiB ring. Refusal names the remedy (close one, or let an idle one expire). |
| Job records | 16 | Builds and benchmarks queue deeper than shells. A finished job's record and output are kept until a new start needs the slot; the **oldest finished** job is then reaped. All-running is a plain refusal. |
| Output ring | 256 KiB per record | The run_build kept-output cap (BUILD_OUT_CAP). Overflow drops the **oldest** bytes, counts them in `dropped_total` (job_status reports it), and the next drain opens with the marker line `[console: N bytes of earlier output were dropped; ...]`. Never silent. |
| One drain | 64 KiB | The shell_exec output cap (SHELL_OUT_CAP). When more remains, the result ends with `[output truncated: N bytes remain buffered; call again to drain more]`. |
| shell_write | 8192 bytes | The type_text per-call cap. |
| Session idle expiry | 30 minutes | Long enough for a human-paced investigation, short enough that a forgotten shell does not live forever. open/write/read refresh the clock; expiry is enforced lazily inside the next gated console call. Jobs do not expire: they run to completion and are reaped by table pressure instead. |
| Read grace | ~300 ms | shell_read/job_output wait briefly (15 ms polls) when the ring is empty and the process is alive, so a write/read pair usually completes in one round trip. It stops the moment output exists or the process exits. |

Ids are monotonic per kind (`s1`, `s2`, …; `j1`, `j2`, …)
and never reused within a server run, so a stale id in a
transcript can never silently land on a different shell.

## The platform seam

console.c's tool layer is platform-free. Below it, one seam
(spawn / write / pump / poll-exit / kill / close for a child
with merged stdout+stderr and a writable stdin) has two
complete implementations:

- **Windows (the target):** anonymous pipes, cmd.exe for
  sessions, `cmd.exe /C` for jobs, CREATE_NO_WINDOW +
  CREATE_SUSPENDED into the kill job (above),
  PeekNamedPipe pumping (the core.c discipline: drain before
  believing an exit), TerminateProcess for kills.
- **POSIX (the bench):** fork/exec of /bin/sh (`-c` for
  jobs), nonblocking pipe pumping, setsid + group kill,
  PR_SET_PDEATHSIG on Linux, SIGPIPE ignored in the spawn
  path so a dead child's stdin fails the call instead of
  killing the server. Exit codes follow core.c's rule
  (128 + signal when signaled).

One honest Windows note: a session's shell is interactive
cmd.exe, so its banner and prompts are part of the output
stream, exactly as they would be at a real console. That is
the truthful behavior of the shell the owner asked for; the
POSIX shell over a pipe prints no prompt.

## Proof (as observed on the bench)

- `tests/test_console.c`: **63 passed, 0 failed.** Ring
  order/wrap/drop accounting (exact byte counts), the id
  grammar, the fragment, ask-first subjects and the
  before-the-gate refusals, the kill-switch refusal, and the
  POSIX flows through the tool layer: directory and
  environment persistence across calls, an exited session
  that still drains and refuses input, origin ownership
  (read, write, and job output), real job exit codes (0 and
  3), job_kill, the 8-session cap, idle expiry at a
  test-shortened 120 ms, stop_all, and the dropped-bytes
  marker on a 300000-byte flood against the 256 KiB ring.
- `tests/smoke-console.sh` against the harness: **32
  checks, all passed.** Nine tools listed; a session opened
  in a confined cwd and a job, end to end in always-allow;
  the journal rule (above); ask-first refusals with the
  recorded subjects; exact-subject grants passing exactly
  the granted calls and refusing the ungranted line; the
  kill switch closing the connection with no session opened.
- `tests/build-check.sh` on this branch, run to completion
  twice (logs under the bench's tether-bench folder): the
  final run is **"BUILD CHECK: all passed"**, 31 PASS
  sections, exit 0. The first run showed one failure in a
  section this branch does not touch — the browser CDP
  live smoke's Chromium endpoint did not come up — and
  that smoke passed in full both on an isolated re-run and
  inside the final complete run; recorded here as the
  bench flake it proved to be, not hidden. (The console
  files are not in the check's lists yet — see the wiring —
  so this proves the branch disturbs nothing the check
  already covers; the console sections join it via the
  wiring below.)
- **The wiring itself was dry-run verified** in a scratch
  copy of this branch (never committed): with section
  "The wiring" below applied verbatim, the real
  `tether-server` binary builds warning-clean (both the
  direct gcc line and the CMake path) and passes
  `tests/smoke-console.sh` (32 checks), `tests/smoke.sh`,
  and `tests/smoke-tools.sh` against it. The coordinator's
  application of the same text should behave identically.
- console.c cross-compiles for Windows warning-clean under
  the build check's MinGW invocation (verified standalone:
  `x86_64-w64-mingw32-gcc -std=c17 -Wall -Wextra`).

Standalone commands (what the wiring turns into sections):

```sh
gcc -std=c17 -Wall -Wextra -O2 -o build/test_console \
    tests/test_console.c server/console.c server/core.c server/json.c
./build/test_console
gcc -std=c17 -Wall -Wextra -O2 -o build/console_harness \
    tests/console_harness.c server/dispatch.c server/console.c \
    server/transfer.c server/sha256.c server/input.c \
    server/browser.c server/core.c server/json.c
./tests/smoke-console.sh ./build/console_harness
```

**What only the workstation can prove:** cmd.exe session
behavior live (banner/prompt flow, CRLF handling, a real
build ridden as a job to completion), the job object's
kill-on-close on a real server exit, and the app's Allow
cards for the new subjects. Nothing above claims those.

## The wiring (coordinator applies at integration)

### 1. `server/tools.c`

Add the include with the others:

```c
#include "console.h"
```

In `tether_tool_call`, beside the F-11 browser delegation
(before the final `return -1;`), add — note the result
summary split, which is the journal discipline for this
area and must not be flattened to a plain mirror:

```c
    /* Operator's Toolkit: the console tools route to
     * console.c, which carries their gate subjects,
     * confinement, ownership, and kill-switch behavior.
     * shell_read and job_output results are command output
     * (arbitrary content), so the journal records fact +
     * size, as it does for shell_exec; the other seven
     * results are designed fact lines and mirror. */
    {
        int crc = tether_console_tool_call(cfg, origin, name, args,
                                           text_out, summary,
                                           summary_len);
        if (crc != -1) {
            if (strcmp(name, "shell_read") == 0 ||
                strcmp(name, "job_output") == 0)
                rsum_fact_size(result_summary, result_summary_len,
                               name, text_out);
            else
                rsum_mirror(result_summary, result_summary_len,
                            text_out);
            return crc;
        }
    }
```

### 2. `server/dispatch.c`

Add the include with the others:

```c
#include "console.h"
```

In the `tools/list` splice block, after the browser
fragment (the current end of the served array), splice the
console fragment the same way:

```c
            /* Operator's Toolkit: the console fragment ends
             * the served array. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_CONSOLE_TOOLS_JSON + 1);
```

In `tether_dispatch_line`'s kill-switch branch, terminate
the console's processes as the connection closes:

```c
    if (tether_kill_switch_engaged(cfg)) {
        tether_console_stop_all();
        tether_journal(cfg, "server", "kill switch",
                       "tether.stop present; closing connection");
        return 1;
    }
```

### 3. `CMakeLists.txt`

Add `server/console.c` to the `tether-server` sources.
(build.bat is a CMake driver and needs nothing.)

### 4. `tests/build-check.sh`

- Add `server/console.c` to the source lists of: the native
  server build, the Windows server cross-compile, and every
  test binary that links dispatch.c (which will now call
  `tether_console_stop_all`): the tool-list fragments test,
  the transfer harness, and the input harness.
- Add a console unit-test section (native), after the
  browser tools section:

```sh
echo "== console tools (Operator's Toolkit), native unit test =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/test_console \
        tests/test_console.c server/console.c server/core.c server/json.c \
        && ./build/test_console > build/test-console-latest.log 2>&1; then
    pass "console tools unit test ($(grep -c '^PASS' build/test-console-latest.log) checks)"
else
    fail "console tools unit test (see build/test-console-latest.log)"
fi
```

- Add the harness + smoke section:

```sh
echo "== console tools, harness + live smoke =="
if gcc -std=c17 -Wall -Wextra -O2 -o build/console_harness \
        tests/console_harness.c server/dispatch.c server/console.c \
        server/transfer.c server/sha256.c server/input.c \
        server/browser.c server/core.c server/json.c; then
    pass "console harness builds natively, warning-clean"
else
    fail "console harness build"
fi

if ./tests/smoke-console.sh ./build/console_harness > build/smoke-console-latest.log 2>&1; then
    pass "console smoke test ($(grep -c '^PASS' build/smoke-console-latest.log) checks)"
else
    fail "console smoke test (see build/smoke-console-latest.log)"
fi
```

### 5. Follow-ups (not required for gating)

- `app/perms.c`'s known-class list: add the console
  subjects (`shell_open`, the `shell_read `/`job_status `
  style prefixes, and free-text subjects for `shell_write`/
  `job_start`, which present exactly like shell_exec's) so
  the app's permission cards name the console class instead
  of any fallback. Server-side gating is unaffected.
- `server/main.c` may call `tether_console_stop_all()` on
  its exit path as a third belt; the job object /
  PDEATHSIG already guarantee no console process outlives
  the server, so this is tidiness, not a fix.
