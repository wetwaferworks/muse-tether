# Server review, 2026-12-14 night: the Operator's Toolkit + CDP wave

Review of the server code that landed on 2026-12-14 (base
563ac30): `server/console.c`, the Scout additions in
`server/filetools.c`, `server/telemetry.c`, and the CDP layer
in `server/browser.c`. Method: read the code, form hypotheses,
and prove or kill each one with a test or a trace before
touching anything. Fixes are one commit each on
`crew/review-server`, each with a regression test that fails
against the pre-fix code. Findings that are real but outside
this area, unprovable on the bench, or unsafe to fix here are
documented below with file, line, trigger, and impact; their
code is untouched.

## Fixed

### 1. HIGH, console.c: shell_write could park the server forever
POSIX `proc_write` used a blocking stdin fd. A session busy
running a foreground command does not read stdin, so writes
fill the pipe and the next `write()` blocks indefinitely.
Proof: with a session running `sleep 30`, five 8192-byte
writes succeeded and the sixth never returned (killed by a
20 s timeout). A first fix attempt (poll before a blocking
write) was itself caught by the regression test: poll
promises some room, and a blocking write larger than that
room still parks mid-write. The landed fix makes the fd
nonblocking at spawn and paces retries with poll() against a
2 s deadline; input the child has not taken is refused
plainly. Commits c5230b5 (tests), 1f5b63c (fix).

### 2. MEDIUM, browser.c: handshake heap overflow + infinite loop
`ws_connect` accumulated response headers into a 16384-byte
buffer and wrote the terminating NUL at `buf[len]`. A peer
sending a bufferful without a header terminator (any non-CDP
service on the port, or a hostile endpoint) drove `len` to
the cap: the NUL landed one byte past the allocation
(AddressSanitizer: heap-buffer-overflow, WRITE of size 1,
browser.c line 838), the take became 0, and the loop spun
forever without consulting its deadline. Fix: one byte is
reserved for the NUL, and a buffer that fills without a
terminator fails the handshake and closes it. Commits
5f7e807 (tests), dd7931f (fix).

### 3. MEDIUM, browser.c: fragmented messages had no size cap
The 8 MiB `WS_MSG_MAX` cap was enforced per frame but not
per message. Proof: 9.5 MiB of continuation fragments were
assembled (assembly length 9,764,864) and stopped only by
the call deadline. Assembly past the cap now loses the
stream and marks the transport dead; the same proof now
stops at exactly 8 MiB in ~100 ms. Commit 9551d22.

### 4. MEDIUM, browser.c: an absurd frame wedged the session
The oversized-frame path in `ws_recv_message` returned NULL
with the comment "the stream is lost" but never set
`g_ws_dead`, and left the parsed header in place: every
later call re-parsed the same header and failed again in
0 ms, `cdp_call` spun until its 10 s deadline, and the
session was never closed. Proof: after a 9 MiB frame header,
the second receive returned NULL after 0 ms with
`g_ws_dead == 0`. The flag is set now, so `cdp_call` and
`cdp_wait_load` close the session on the next pump, as they
already do for a close frame. Commit c7fe574.

### 5. MEDIUM, filetools.c: tail_file buffered a whole line of any size
`read_line_dyn` read a line whole; the 2048-char display cap
applied afterwards. For a one-line file that defeats
tail_file's streaming promise. Proof: tailing a file with a
200 MiB single line cost 201 MiB of child peak RSS to show a
2 KiB excerpt. Lines are still consumed to their newline,
but at most 1 MiB is stored; the same proof now peaks at
2 MiB, output unchanged. Commits 3488ac1 (tests), 46b58c2
(fix).

### 6. MEDIUM, filetools.c: copy_file's no-overwrite refusal had a race
`confine_pair_or_explain` refuses an existing destination,
but POSIX `rename()` replaces unconditionally, and the check
and the rename are separated by the entire copy. Proof: a
destination planted with sentinel content the moment the
staging file appeared was silently destroyed while the copy
reported success (256 MiB copied). The no-overwrite arrival
is now `link()` + `unlink()`, which fails atomically with
EEXIST. Windows never had the hole (MoveFileExA without
REPLACE_EXISTING already fails). Commit 8361153.

### 7. MEDIUM, filetools.c: search_files phantom lines in glob mode
The line loop detected end-of-file by testing the byte
before the cursor for `'\n'`, but the previous pass had
already overwritten that newline with `'\0'`, so the guard
never fired: every file was searched as if it had one more
empty line, and an empty file as if it had a line 1. Glob
patterns matching the empty string turned those into
phantom hits with invented line numbers. Proof: a glob `*`
search over a one-line file and an empty file reported
3 hits in 2 files (`real.txt:2:`, `empty.txt:1:`) where
1 hit in 1 file exists. Lines are now bounded by the buffer
end via memchr; a real blank line still hits. Commit
c290f45.

### 8. LOW, console.c: killed jobs reported a placeholder exit code
POSIX `proc_kill` reaped the child and discarded its wait
status, and `proc_poll_exit` returned "exited" for a reaped
process without writing the code, so `tool_job_kill`'s
placeholder initializer (`int code = 1`) became the recorded
exit code. Proof: a SIGKILLed `sleep 30` reported
`exit_code: 1` from both job_kill and job_status. The status
is now remembered where the reap happens (128 + signal, the
convention already used elsewhere); a killed job reads 137.
Windows was not affected (GetExitCodeProcess reports the
real TerminateProcess code). Commit 0c12fd9.

### 9. LOW, console.c: children inherited the server's open files
The POSIX spawn closed only its own two pipes, so every
other server fd (the listener, the journal, other sessions'
and jobs' pipes) leaked into spawned children. Proof: a job
running `ls /proc/self/fd` listed a sentinel fd opened by
the parent process; an inherited pipe write end would also
hold that pipe open past its owner's death. The child now
closes everything past stderr before exec. Commit c655c09.

### 10. LOW, telemetry.c: GPU numeric fields wrapped on overflow
`parse_uint_field` accumulated digits with no overflow
check, so a field past LLONG_MAX wrapped into a
plausible-looking wrong figure that system_stats would
print as fact. Proof: the field `9999999999999999999999999`
parsed as 1590897978359414783. The parser's contract is that
a line whose figures do not parse cleanly is skipped whole;
an overflowing field now fails the parse, so the line is
skipped. Commits 9aabd81 (fixture), 6c83434 (fix).

## Documented, not fixed

### A. core.c: subprocess deadlines are iteration-counted, not wall-clock (pre-existing; outside this review's area)
`server/core.c`, POSIX `tether_run_argv` (line 569; the read
loop at lines 606-640). Two proven defects:
- The data path `continue`s past the deadline bookkeeping,
  so a flooding child postpones its own timeout. Proof: a
  compiled flooder with an 800 ms timeout returned at
  ~2.5 s. A producer with no read gaps postpones the kill
  indefinitely.
- The timeout kill reaches only the direct child. A
  grandchild that inherits the pipe prevents EOF, and the
  loop exits only via the `timeout + 5000` safety net.
  Proof: `sh -c "sleep 5"` with a 500 ms timeout returned
  after 5.01 s (dash forks `sleep`; the SIGKILL hit the
  shell, the grandchild held the pipe).
Impact on tonight's code: telemetry's probes run under
`tether_run_argv` with documented "hard timeouts"
(2500 ms / 4000 ms), so a probed program that floods output
or double-forks can hold the server thread well past them;
the older `shell_exec` / `run_build` share the exposure.
Suggested remedy for core.c's owner: track a wall-clock
deadline checked on every iteration including the data path,
kill the child's process group (console.c already setsids
and group-kills), and stop waiting for EOF once the kill
lands. The Windows `tether_run_shell` (line 461) has the
same shape: its inner PeekNamedPipe drain loop can spin on
a flooding child without consulting its timeout.

### B. filetools.c: move_file's same-volume rename window (LOW)
`server/filetools.c` line 1520 (POSIX branch). The
no-overwrite check (`confine_pair_or_explain`) and the
`rename()` are separated only by the gate lookup and an
fs_info, but POSIX rename still replaces unconditionally,
so a destination created inside that small window is
clobbered, and directories cannot use the link() remedy
applied to copy_file. The cross-volume path goes through
do_copy and is fixed by finding 6. Trigger needs a local
racer acting inside a granted call's sub-millisecond
window; noted for completeness.

### C. telemetry.c: POSIX top_processes matches samples by pid only (LOW, theoretical)
`server/telemetry.c` lines 974-1018. Two snapshots 250 ms
apart are matched on pid alone (line 1000), and the tick
delta is unsigned (line 1009). If a pid were reused inside
the window by a process with fewer accumulated ticks, the
delta wraps and cpu_percent becomes absurd. Reuse needs a
full pid-space wrap within 250 ms, so this is not reachable
in practice; the Windows side already matches on pid +
creation time. Suggested remedy: record the process start
time (/proc/<pid>/stat field 22) in the snapshot on POSIX
too, match on it, and skip a pair whose delta underflows.
Not fixed here: the matching code is static, not
unit-testable in isolation, and the trigger is theoretical.

### D. console.c: Windows proc_write has the proven defect's shape (unexecuted)
Finding 1 is proven on POSIX. The Windows `proc_write`
issues blocking `WriteFile` calls on the child's stdin pipe
handle, which can park the same way when the child is not
reading and the pipe fills. The POSIX remedy (nonblocking
fd + poll) does not translate directly; the Windows remedy
is `SetNamedPipeHandleState(PIPE_NOWAIT)` on the write
handle, or overlapped I/O. Flagged for the workstation pass;
not changed blind.

### E. console.c: Windows proc_pump drain is unbounded (observation)
The POSIX pump was suspected of the same class of hang and
the hypothesis was killed by testing (below). The Windows
pump loops on PeekNamedPipe with no work bound; Windows
scheduling differs and it cannot be executed on the bench.
Observation only, no defect claimed.

### F. filetools.c: file_info's inside-root report is case-sensitive (Windows, cosmetic)
`fs_info`'s root-containment report compares prefixes
case-sensitively; on Windows a canonical path and a
configured root differing only in case would report
"inside_file_root: no" for a file that is inside. This is a
reported fact in file_info's output, not a confinement
decision (confinement goes through tether_confine_path);
verify on the workstation.

## Hypotheses tested and killed

- **console proc_pump can hang the server on a flooding
  child (POSIX).** Tested against three producer shapes
  (coreutils `yes`, a compiled 64 KiB-chunk flooder, two
  flooders sharing one pipe): job_status returned promptly
  every time. On Linux the reader drains the pipe to zero
  before a blocked writer is rescheduled, so the nonblocking
  read reliably sees EAGAIN and the pump returns. No change.
- **search_cb chunk-boundary line splitting.** The
  implementation reads each file whole (up to the 1 MiB scan
  cap) and splits lines in the buffer; there are no chunk
  boundaries to split across. The real defect in that loop
  was the phantom line (finding 7).
- **core.c tether_run_argv pipe handling (zombies,
  deadlock on quiet children).** It reaps correctly and
  drains while the child runs; the defects found there are
  the deadline defects documented in item A, not reaping.

## Reviewed, no issue found (what was exercised)

- **console.c**: ring arithmetic including the oversize-chunk
  tail-keep case, id parsing, ownership checks on every
  read/write/close/status/output/kill path, kill-switch
  re-check, session/job caps and reaping, idle expiry: the
  crew's 63 checks plus this review's proofs. Gate order is
  confine, then gate, then act, on every tool.
- **filetools.c**: the walk never descends into symlinked
  directories, search re-confines every file before reading
  (a link target outside the roots is skipped and counted),
  the copy staging file is created O_EXCL|O_NOFOLLOW and
  fstat-verified, make_dir confines every ancestor in
  parents mode, and the fragment is test-pinned against
  delete-like tool names. The crew's 92 checks cover these;
  this review re-read the same paths and found the three
  defects above, no others.
- **telemetry.c**: gate precedes every OS read in all five
  tools; /proc/stat parsing anchors on the last ')' (utime
  and stime land on the right tokens); the nvidia-smi parser
  omits an [N/A] util rather than inventing one, and
  temperatures are omitted entirely rather than fabricated;
  disk_usage states its truncation and reports totals as a
  lower bound; find_on_path resolves bare names only, by
  hand, with hard probe timeouts (subject to item A).
- **browser.c**: the frame parser's resumability across
  timeouts, ping-to-pong with assembly preserved, control
  frame truncation at 125 bytes, send-side length encodings,
  http_get_body bounds, and cdp_call's handling of unmatched
  response ids were re-read; the crew's live Chromium smoke
  (19/19) plus this review's socket-level tests cover the
  layer. Typed text never enters gate subjects or journal
  summaries (browser_act keeps it out by construction).
- **Journal discipline** (dispatch.c / tools.c): the
  dispatcher journals only the tool-supplied summary, never
  result text generically; search_files and tail_file
  results (file content) and shell_read / job_output results
  (command output) are wired fact-and-size only. The one
  deliberate exception is by design: shell_write's summary
  is its gate subject, the input text itself, exactly as
  shell_exec's subject is the command.

## Build check

Full `tests/build-check.sh` run on this branch: see the
final section of the crew report that delivered this branch
(the log is preserved with the bench records). New test
counts from this review: test_console 71 (was 63),
test_filetools 104 (was 92), test_telemetry 68 (was 66),
test_browser_ws 13 (new).

Two things the first full run surfaced, both chased down:

- **This review's own WS test had a race** (fixed in
  f47f180): after the reader hit the message cap, the test
  closed the peer socket while its writer thread was still
  blocked writing to it, and the process died of SIGPIPE
  before flushing output (the section log was empty). It
  had passed standalone only because the cancel usually won
  the race. The writer is now cancelled and joined before
  anything closes, and the test ignores SIGPIPE, as the
  product does. 15 consecutive runs pass, including under
  load.
- **The console flood check is timing-sensitive under CPU
  load, on unmodified main too.** The first full run failed
  "flow: a >256 KiB flood reports its dropped bytes in a
  marker" (the Toolkit crew's test, not one of this
  review's): it polls shell_read for 40 x 25 ms of wall
  clock while 300 KiB is produced by external shell
  processes. A concurrent CMake build was running on the
  bench during that run. Evidence it is pre-existing and
  environmental, not a regression from this branch: the
  pristine 563ac30 test_console fails the same check 4/4
  under synthetic CPU load and passes 6/6 unloaded; this
  branch behaves identically (1 failure in 6 runs while the
  foreign build was active, clean once it finished). The
  changes on this branch do not touch the pump/drain path
  the check exercises. Flagged here for the Toolkit crew;
  the check's polling budget is theirs to widen.
