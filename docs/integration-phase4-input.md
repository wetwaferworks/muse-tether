# Phase 4 Integration Note: Desktop Input Control (F-01)

Crew: Phase 4 INPUT CONTROL crew (map row F-01). Branch:
`phase4/input`, from main 79dfe25 (verified by ls-remote at
dispatch; main had not moved). One area only: server/input.c/h
(new), the three build lists, and tests. Charter exclusions
honored: `server/tools.c`, `server/dispatch.c`, `app/agent.*`,
`server/chatd*`, `docs/CHAT-SPAN.md` untouched; `app/` untouched
entirely (see the operator-activity section for why, and what
the coordinator's follow-up is). Authorization of record: JD,
Sun Dec 13, 2026, 7:08 PM EST: "Yes, go ahead with Phase 4."

## What landed

- `server/input.h` / `server/input.c`: the F-01 tools in the
  transfer crew's registration pattern:
  `tether_input_register()` (returns 6),
  `TETHER_INPUT_TOOLS_JSON`, and `tether_input_tool_call()` with
  the `tether_transfer_tool_call` contract (0 success, 1 error,
  -1 not an input tool). Five acting tools, each one discrete
  gated call, never a raw input stream:
  - `mouse_move {x, y}`: SetCursorPos to absolute coordinates.
  - `mouse_click {button, x?, y?}`: button is left, right, or
    middle; the coordinate pair, when given, moves first; the
    click itself is SendInput down+up.
  - `mouse_scroll {delta, x?, y?}`: delta is whole wheel
    notches in -100..100, never zero, sent as
    MOUSEEVENTF_WHEEL with delta * WHEEL_DELTA.
  - `key_press {keys}`: one chord of named keys via SendInput
    (press in order, release in reverse order).
  - `type_text {text}`: SendInput with KEYEVENTF_UNICODE per
    UTF-16 code unit; 8192-byte per-call cap.
  - `input_status {}`: read-only, ungated (the machine_status
    shape); reports the announcement and yield state below.
- The panic stop and local-hands-win mechanism, server side
  (next section), and the server-visible announcement state.
- Tests: `tests/input_harness.c` and `tests/smoke-input.sh`,
  wired into `tests/build-check.sh`. The harness links the real
  dispatch.c, core.c gate/journal, and json.c, and supplies the
  two symbols dispatch.c needs from tools.c exactly as the
  transfer harness does: TETHER_TOOLS_JSON (here, the input
  fragment itself, single-sourced through the
  TETHER_INPUT_TOOLS_JSON_LITERAL macro in input.h) and a
  tether_tool_call that delegates to tether_input_tool_call,
  then tether_transfer_tool_call (dispatch.c splices the
  transfer fragment into tools/list, so its handler must
  exist). Everything on the wire is the product code path
  except that one routing shim.
- Build lists: `server/input.c` added to all three
  (tests/build-check.sh native + Windows cross lines,
  build.bat, CMakeLists.txt). Until the wiring below lands,
  the product server binary links the input objects but
  exposes no input tools (tools.c/dispatch.c are the routing
  points); that is deliberate, not an oversight.

## Gate subjects (new; grants.txt patterns match these)

| Tool | Subject | Journal summary |
| --- | --- | --- |
| mouse_move | `mouse_move` | `mouse_move to (<x>, <y>)` |
| mouse_click | `mouse_click` | `mouse_click <button>` or `mouse_click <button> at (<x>, <y>)` |
| mouse_scroll | `mouse_scroll` | `mouse_scroll delta <n>` (plus `at (<x>, <y>)` when given) |
| key_press | `key_press <keys>` | the subject itself |
| type_text | `type_text (<n> chars)` | the subject; on Windows, extended with `-> class <cls> title <title>` of the foreground window |
| input_status | (ungated, read-only) | `input_status` |

Per the map: the mouse subjects are the bare tool names, and
the coordinates ride the journal summary, never more. Every
tool follows the systools order: validate arguments, build the
subject, check the kill switch, check the gate, check the
yield, then act. The gate is checked before any platform code
runs; in ask-first mode an ungranted call never reaches the OS,
which the smoke suite proves (a refusal never contains the
bench unavailable answer).

## The journaling rule, as implemented

Held without exception, in three places:

1. **type_text content is never journaled, echoed, or placed
   in any string the dispatch journal can see.** The subject,
   the summary, and the Windows result text carry the character
   count and the foreground window's class and title only.
   input.c never copies the text anywhere except the SendInput
   buffer. The smoke suite types a marker string and asserts
   its absence from the result text, the
   permission-requests.log, and tether.journal, in both
   always-allow and ask-first modes; the journal line reads
   `type_text (18 chars)`.
2. **key_press cannot spell a secret.** Its grammar is one
   chord (at most 6 keys) of named keys joined by `+`: the
   KEY_NAMES table (ctrl/control, alt, shift, win/windows,
   enter/return, esc/escape, tab, space, backspace, capslock,
   delete/del, insert/ins, home, end, pageup, pagedown, the
   four arrows), f1..f24, or a single letter/digit key. A
   multi-character token that is not a named key is refused
   with an explanation that points at type_text. So the
   subject `key_press <keys>` names an action (a shortcut),
   never content: a password-shaped string sent as `keys`
   fails to parse, the refusal text does not echo it, and the
   journal records only the parse refusal. The smoke suite
   proves all three with the same marker string.
3. **input_status carries counts, names, and times only.**

One honest note on the type_text summary: the map itself
directs the target window's class and title into the summary
"where available", and that is what the Windows path does
(foreground window at act time, collapsed to one line by
tether_oneline). A window title is the owner's own desktop
metadata, in the same class as the F-09 window titles; it is
never the typed content.

## The panic stop: design and honest limits

Two layers, both server side:

- **The kill switch (tether.stop) stops input like every
  tool.** Verified, not assumed: dispatch.c checks
  `tether_kill_switch_engaged` before handling ANY request
  line and closes the connection; the smoke suite places
  tether.stop in the data directory and proves no input tool
  runs, no result is served, and the refusal is journaled.
  Each input tool additionally re-checks the switch itself
  before the gate, so a direct caller of input.c is stopped
  too.
- **Local hands win (the yield).** On Windows, after the gate
  and before every action, the tool reads GetLastInputInfo,
  which reports the tick of the last LOCAL input event;
  injected SendInput events do not advance it, which is what
  makes the comparison usable. State machine:
  - A baseline tick is taken at the first gated call and
    refreshed after every successful remote action.
  - A gated call that finds a newer local tick than the
    baseline does NOT act: the yield latches, the refusal text
    says so, and the journal summary gains
    `[yielded: local input]`.
  - While yielded, a call acts only when it is a fresh gated
  call (every call is gated; there is no resume side channel)
    AND the local tick has not advanced past the latching
    tick, i.e. the owner's hands have been still since the
    latch. That call clears the yield and becomes the new
    baseline. Newer local input while yielded re-latches at
    the newer tick and the call does not act.
  - No remote call can outrank the local hands: there is no
    argument, grant, or mode that skips the yield check.

Honest limits, stated plainly:

- The check is per call, not continuous. A local touch that
  lands DURING one discrete action cannot retract that action;
  it yields the NEXT call. The actions are deliberately
  discrete and small (one move, one click, one chord, one text
  run of at most 8192 bytes), so the exposure is one action.
  A continuous dead-man monitor inside long actions is not
  claimed and not built.
- GetLastInputInfo tick counts wrap at about 49.7 days of
  uptime; a wrap reads as local activity and yields once,
  which fails safe (a refusal, never an unranked action).
- On the bench there is no desktop and no local input to
  detect: the yield state exists, never triggers, and
  input_status reports `local_input_detection: unavailable on
  this machine (no Windows desktop)`. The yield state machine
  is compiled warning-clean for Windows but has never run
  against a real desktop; its proof is a workstation item.
- The tray half of the panic stop's home (U-13: the tray
  indicator that doubles as the panic stop) is app side and
  is the coordinator's follow-up, below.

## The operator-activity surface: what is server side, what is follow-up

The map (U-10/U-13 pointer in F-01) requires that while remote
input acts, the Tether window visibly announces it: a
persistent indicator naming that remote input is live and
which tool is acting.

Server side, landed here: the announcement STATE. While an
input tool acts, input.c holds the acting tool's name in a
server-visible state (set immediately before the platform
call, cleared immediately after), and keeps the last acting
tool, its UTC time, the action count, the yield state, and
the kill switch state. `input_status` reports all of it:

```
remote_input: idle | live (<tool> acting) | yielded to local input (a fresh gated call resumes)
last_tool: <name or none>
last_action_utc: <timestamp>
actions: <n>
local_input_detection: available (GetLastInputInfo) | unavailable on this machine (no Windows desktop)
kill_switch: clear | engaged
```

App side, deliberately NOT forced by this crew: a parallel
app crew is working in app/ on branch phase4/app-surfaces, and
the charter for this area says to keep the app footprint
minimal and not collide. This crew touched no app file. The
coordinator's follow-up, in the app crew's own time:

1. Render the announcement state as the persistent indicator
   in the Tether window (and the tray, per U-13, where the
   indicator doubles as the panic stop's home: a tray action
   that writes tether.stop is the owner's one-click stop).
   The app already talks to the server; polling input_status
   (or watching the journal, which records every acting call
   by subject) is enough to drive it.
2. Extend app/perms.c's known-class list with the input
   subjects so the U-10 prompt cards name the input class
   instead of the shell_exec fallback (the same follow-up the
   server-hands crew recorded for F-09/F-10; server-side
   gating is unaffected either way).

## The wiring snippet (coordinator applies at integration)

In `server/tools.c`:

1. Add the include with the others:

```c
#include "input.h"
```

2. Route the calls: in `tether_tool_call`, beside the F-06
   transfer delegation (before the final `return -1;`), add:

```c
    {
        int irc = tether_input_tool_call(cfg, origin, name, args,
                                         text_out, summary,
                                         summary_len);
        if (irc != -1) return irc;
    }
```

In `server/dispatch.c`:

3. Add the include with the others:

```c
#include "input.h"
```

4. Extend the tools/list splice: the existing block splices
   TETHER_TRANSFER_TOOLS_JSON into TETHER_TOOLS_JSON. Add the
   input fragment the same way, so the served list is one
   array (the transfer fragment's closing bracket is stripped
   and the input fragment's kept):

```c
        {
            size_t n = strlen(TETHER_TOOLS_JSON);
            if (n && TETHER_TOOLS_JSON[n - 1] == ']') n--;
            sb_putn(&result, TETHER_TOOLS_JSON, n);
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_TRANSFER_TOOLS_JSON + 1);
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_INPUT_TOOLS_JSON + 1);
        }
```

That is the whole wiring: gate, journal, kill-switch, and
yield behavior live inside input.c and dispatch.c already, in
the same shapes as systools.c and transfer.c. After wiring,
the product tools/list carries 14 + 5 + 6 = 25 tool objects;
`tether_input_register()` returns 6 for a startup sanity check
if wanted.

## Bench results (this branch, this bench)

- `tests/build-check.sh`: fully green, all sections. Server
  builds natively and cross-compiles for Windows (MinGW win32
  flavor from the bench toolroot), both warning-clean with
  server/input.c in the lists; the app cross-compile and every
  pre-existing suite stay green (smoke 35, smoke-tools 28,
  smoke-hands 22, smoke-listener 25, transfer unit 52,
  transfer wire 15, chatd 38, session 25, panels 54, perms
  139, settings 103, voice 49).
- `tests/smoke-input.sh` (new, wired into build-check.sh):
  31/31, through the harness described above. It proves the
  six tools list (the five acting tools plus input_status);
  all five acting tools answer honestly unavailable under
  always-allow; ask-first fails closed for each of the five
  subjects with the subject recorded in
  permission-requests.log and no platform answer leaking
  through a refusal; exact grants pass exactly the granted
  calls (a mouse_move-only grant leaves mouse_click refused);
  the journaling rule (marker string absent from result text,
  requests log, and journal; journal carries
  `type_text (18 chars)`, the mouse_move coordinates, and the
  key_press subject); the key_press grammar refusal of a
  free-text spec; input_status reporting the state ungated;
  and the kill switch closing the connection before any input
  tool runs.
- Pre-existing bench noise, recorded for honesty: the settings
  unit test's compile prints -Wformat-truncation warnings from
  app/config.c (untouched by this crew; the test itself passes
  103/103). They predate this branch and are not an F-01
  regression.

## Proven / not proven (kept distinct, per the map)

- Proven on the bench (compile and protocol level, F-01's own
  bench line): the tool surface and fragment, the gate per
  subject with fail-closed ask-first behavior and exact
  grants, the journal shapes, the journaling rule for typed
  content and password-shaped key presses, the kill switch's
  stop, input_status as the queryable announcement state, and
  warning-clean native + Windows builds of the Windows code
  paths.
- Implemented but not bench-provable: the Windows action paths
  (SetCursorPos, SendInput for click/scroll/chord/Unicode
  text) and the GetLastInputInfo yield state machine. They are
  compiled for Windows and have never run against a real
  desktop, because the bench has none. No bench claim is made
  for them.
- Not done, by charter: the tools.c/dispatch.c wiring
  (coordinator, snippet above) and the app-side indicator
  rendering (coordinator/app crew follow-up, above).

## Workstation list (JD / Cortana, at the desk)

1. After integration, build with build.bat and run the real
   proof, the one the map names: JD watching his own cursor
   move. mouse_move to a named coordinate, a click, a scroll,
   a chord (alt+tab), and a short type_text into a scratch
   window, each under the live gate.
2. The panic stop, live: while a short sequence of remote
   calls runs, JD touches his own mouse or keyboard; the next
   call must refuse with the yield text, and a fresh call
   after his hands are still must resume. Then the same with
   tether.stop dropped into the data directory mid-session:
   the connection must close.
3. Journal inspection after the session: confirm the
   type_text lines carry counts and the target window's class
   and title, and that nothing typed appears anywhere in
   tether.journal or permission-requests.log.
4. The MSVC build through build.bat with input.c in the list
   (the bench proves MinGW only), and the new subjects
   surfacing on the app's permission cards (with the perms.c
   class-list follow-up above, the cards will name the input
   class properly).

## Vocabulary

Landed: server/input.c/h (five acting tools plus
input_status), the yield and announcement state, the build-list
entries, the harness and smoke suite, and this note, on branch
phase4/input. Implemented: the Windows SendInput/SetCursorPos
paths and the GetLastInputInfo yield state machine, compiled
warning-clean for Windows, not run on a desktop.
Bench-verified: tools/list presence, gate behavior per
subject, grant exactness, honest-unavailable answers, the
journaling rule, and the kill switch stop, all at compile and
protocol level, reported as F-01's own bench line.
Incomplete: the coordinator wiring (snippet above), the
app-side indicator rendering, and every workstation item;
the real proof (JD watching his cursor move) is a workstation
item and is not claimed here.
