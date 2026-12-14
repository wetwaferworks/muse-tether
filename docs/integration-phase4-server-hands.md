# Phase 4, server hands: integration note (F-09, F-10)

Crew: Phase 4 server hands. Branch: phase4/server-hands, from
main 12adee8 (verified by ls-remote at campaign start; main had
not moved). One area only: server/, plus build lists and tests.
Nothing in app/, docs/CHAT-SPAN.md, or the Phase 3 conversation
layer was touched.

## What landed

### F-09. Window and process management (ADAPT)

New files server/systools.c and server/systools.h carry three
structured, gated tools, wired into server/tools.c exactly as
the existing nine are (tools/list entry plus a dispatch branch
in tether_tool_call):

- `list_windows {}`: visible, titled top-level windows on the
  workstation: handle, owning pid, window class, title.
  Windows: EnumWindows with IsWindowVisible and a non-empty
  title, GetWindowThreadProcessId, GetClassNameA.
- `list_processes {}`: pid, parent pid, thread count, and
  executable name for every process. Windows: toolhelp
  snapshot (CreateToolhelp32Snapshot / Process32First/Next).
- `process_control {action, path?, pid?}`: action is one of
  start, focus, stop. Start uses CreateProcessA with the path
  quoted as the program token and reports the new pid. Focus
  finds a visible titled window owned by the pid, restores it
  if iconic, and brings it to the foreground; a pid with no
  window is an honest error, not a silent success. Stop opens
  the process with PROCESS_TERMINATE and terminates it.

### F-10. Clipboard access (ADAPT)

Also in server/systools.c:

- `clipboard_read {}`: text only (CF_UNICODETEXT, converted to
  UTF-8), capped at 1 MiB like read_file; a larger clipboard is
  refused plainly with its size. The content returns only
  through the result's content channel, the channel dispatch
  does not journal (the capture_screen precedent). The text
  channel, the journal summary, and the recorded gate subject
  carry only the fact and size of the read.
- `clipboard_write {text}`: places UTF-8 text on the clipboard
  as CF_UNICODETEXT, capped at 1 MiB. The result text and
  journal summary carry only the byte count; the written
  content is never echoed or journaled.

Image carriage is not in these tools; it rides F-06 transfers,
as the map directs.

## Gate subjects (the exact strings grants match against)

| Tool / action | Subject |
| --- | --- |
| list_windows | `list_windows` |
| list_processes | `list_processes` |
| process_control start | `process_start <path>` |
| process_control focus | `process_focus <pid>` |
| process_control stop | `process_stop <pid>` |
| clipboard_read | `clipboard_read` |
| clipboard_write | `clipboard_write (<n> bytes)` |

Every action class is its own subject. Process termination
(`process_stop`) is a gated class of its own and is never
folded into a broader grant; the smoke suite proves a
`process_focus 4242` grant does not pass a `process_stop 4242`
call. The gate is checked before any platform code runs, in
the filetools discipline (subject, gate, act): in ask-first
mode an ungranted call is refused by the permission model and
never reaches the OS, which the suite also proves (a refusal
never contains the bench unavailable answer).

## Bench results (bench-verified)

- tests/build-check.sh: fully green. Server builds natively
  and cross-compiles for Windows (MinGW win32 flavor from the
  bench toolroot), both warning-clean for the new sources
  (verified file by file as well as in the full build); the
  app cross-compile and every unit suite stay green.
- tests/smoke.sh 35/35, tests/smoke-tools.sh 28/28,
  tests/smoke-listener.sh 25/25: unchanged, still green.
- tests/smoke-hands.sh (new, wired into build-check.sh):
  22/22. It proves the five new tools appear in tools/list;
  all seven call forms answer honestly unavailable under
  always-allow on the bench; ask-first fails closed for each
  new subject with the subject recorded in
  permission-requests.log; exact grants pass exactly the
  granted calls through to the honest bench answer; and the
  clipboard discipline: a marker string written through
  clipboard_write appears in neither the result text, the
  permission-requests.log subject, nor tether.journal (the
  journal records `clipboard_write (18 bytes)`).
- Build lists: server/systools.c added to all three
  (tests/build-check.sh native and cross lines, build.bat,
  CMakeLists.txt), following the Phase 2 Area T precedent.
- One pre-existing bench flake, recorded for honesty: on one
  re-run, tests/test_panels.c segfaulted because /tmp/panels-test
  did not exist (its helper writes into that directory without
  creating it). The identical failure reproduces on a pristine
  main build, and with the directory present both main and this
  branch pass it (54 checks, 0 failures). It is unrelated to
  this area (app/panels, untouched here) and is noted so the
  coordinator does not chase it as a Phase 4 regression.

## Honest limits and what awaits the workstation

- Bench proof is compile and protocol level, exactly as the
  map's sequencing note frames this class of tool. The Windows
  code paths (window enumeration, process snapshot, start,
  focus, terminate, clipboard get/set) are compiled
  warning-clean for Windows but have never run against a real
  desktop on the bench, because the bench has none. Every tool
  answers honestly unavailable there instead.
- Awaiting JD's workstation: list_windows and list_processes
  returning a real desktop's contents; process_control starting
  a program, focusing its window, and stopping it under live
  gates; clipboard_read returning real copied text and
  clipboard_write placing text JD can paste; the MSVC build
  through build.bat with systools.c in the list; and the new
  subjects surfacing on the app's permission cards.
- One app-side note for the coordinator, not changed here
  (app/ is outside this crew's area): app/perms.c derives a
  request's tool class from a fixed list of known classes, so
  the new subjects will display under its shell_exec fallback
  on the card until that list is extended. Server-side gating
  is unaffected: grants match the exact subject strings above
  regardless of the card's class label.

## Vocabulary

Landed: the five tools, their wiring, the build-list entries,
and the smoke suite, on branch phase4/server-hands.
Implemented: the Windows paths, compiled but not run on a
desktop. Bench-verified: gate behavior per subject, tools/list
presence, honest-unavailable answers, grant exactness, and
clipboard non-journaling. Incomplete: nothing in the charter;
the workstation items above are the expected next proof, not
bench claims.
