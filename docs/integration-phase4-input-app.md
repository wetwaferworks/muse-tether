# Phase 4 Integration Note: F-01 App Side (the visible half of input control)

Crew: Phase 4 F-01 APP-SIDE crew. Branch: `phase4/input-app`,
from main 35cde1e (verified by ls-remote at dispatch; main had
not moved). Authorization of record: JD, Sun Dec 13, 2026,
7:08 PM EST: "Yes, go ahead with Phase 4."

Charter sources: docs/OPENBOT-FEATURE-MAP.md row F-01 (input
control is never silent and never invisible) and the app-side
follow-up section of docs/integration-phase4-input.md. Area
honored: `app/` plus tests, and this note. `app/panels.c`,
`app/agent.*`, `server/`, and `docs/CHAT-SPAN.md` untouched;
no new app files, so no build-list changes were needed (the
view-model lives in the existing tray module, which every build
list already carries). Commits: 3fa011e (perms classes),
1c9e78c (view-model + tray), 0207002 (main.c wiring).

## What landed

### 1. Perms classes for the input subjects (U-10)

`app/perms.c`'s known-class list gains, in the F-09/F-10 pattern
exactly: `mouse_move`, `mouse_click`, `mouse_scroll`,
`key_press`, `type_text`. Derivation is whole-first-token, so
near-miss prefixes (`mouse_mover`, `type_textual`,
`key_pressed`) still fall through to shell_exec, bench-proven.
`input_status` is ungated and read-only: it never appears in
permission-requests.log and deliberately has no class and no
card.

Prompt lines, plain language, stating what would happen:

- mouse_move / mouse_click / mouse_scroll: what the action is,
  which connection requested it, and that the subject is the
  bare tool name (coordinates, button, and amount ride the
  server's journal summary, not the subject).
- key_press: the subject names a chord of named keys, never
  typed text.
- type_text: the character count from the subject's recorded
  ` (<n> chars)` shape (a new `subject_char_count` helper in the
  clipboard_write byte-count pattern), and the statement that
  the typed content itself is never recorded, in the subject,
  the journal, or the card. No content is ever shown, because
  the subject never carries any. A bare `type_text` subject
  without the recorded shape renders with no invented count.

### 2. The view-model (app/tray.c/h, pure, bench-tested)

- `mt_input_parse_status(text, &st)`: parses the server's
  input_status payload line by line, in the
  perms_parse_listener_line pattern. The `remote_input:` value
  is recognized in exactly three shapes: `idle`,
  `live (<tool> acting)` with a validated tool name, and
  `yielded to local input ...`. Last tool, last-action UTC,
  action count, detection availability, and kill-switch state
  are taken only in their exact shapes. Anything else (missing
  payload, an error answer, a malformed live line) returns 0
  and leaves the status at MT_INPUT_UNKNOWN. There is no code
  path by which unparseable text reads as live.
- `mt_input_indicator_model(st, &ind)`: the window banner.
  Level 2 live (names the acting tool, plus the action count),
  level 3 yielded (local hands have control; last tool and time
  in the detail), level 4 stopped (kill switch engaged outranks
  the announcement), level 1 unknown (a quiet line claiming
  neither live nor idle), level 0 idle: **absent**. Idle is
  absent by decision, per the map's "persistent while acting"
  wording: the banner exists while input acts, yields, is
  stopped, or cannot be accounted for; a quiet idle needs no
  banner, and the tray still labels the idle state.
- Tray: `mt_tray_input_tooltip` appends the input state to the
  connection tooltip (LIVE names the tool). The extended menu
  model `mt_tray_menu_model_input` adds, after the connection
  label, a remote-input label naming the state, and the panic
  stop item; the base `mt_tray_menu_model` is unchanged (its
  existing tests pass unmodified). `mt_tray_set_input_status`
  stores the latest status in the Windows tray plumbing, so
  the tooltip and the menu the user actually opens both follow
  it.

### 3. main.c wiring (minimal and additive, 101 insertions)

- Poll: on the existing 2 s IDT_PERMS_POLL timer (the perms
  cadence precedent), when connected and no call is in flight,
  the app issues `input_status {}` through the existing
  connection and marks it poll-issued. The wire is one call at
  a time, so a busy window skips a beat and the indicator keeps
  its last honest state rather than guessing a fresher one.
- Results: every input_status result refreshes the indicator
  and tray. A poll-issued result does so silently (no chat
  card every 2 s); a user-clicked input_status keeps its card,
  like every other tool. An error result sets unknown.
- Paint: the banner is drawn last in paint(), full width
  directly under the title bar, 30 px, red fill for live and
  stopped, accent for yielded, card fill for unknown. The
  quiet unknown strip shows only while connected; disconnected,
  the STATUS line and the tray label already carry it, and a
  banner would only cover the rail header.
- Honest resets: Disconnect and WM_TETHER_GONE reset the state
  to unknown, never to idle (an unreachable server is unknown,
  full stop). A new connection clears any stale poll flag.
- The tray panic stop: the menu item posts
  MT_TRAY_CMD_PANIC_STOP, which main.c routes to the existing
  `perm_kill_switch()` action (the rail kill switch's own
  path: `perms_engage_kill_switch` writes tether.stop, journals
  it, and posts the explanatory card). One home in the tray,
  one mechanism, no second stop path. Once engaged, the tray
  menu's panic item becomes a disabled label ("Kill switch
  already engaged (tether.stop)"), the tooltip says so, and the
  banner shows level 4. A successful rail kill switch updates
  the tray state at once, without waiting for a poll the
  stopped server may never answer.

## Bench results (this branch, this bench)

`tests/build-check.sh`: **all passed**, including the app
Windows cross-compile, warning-clean. Section counts: server
smoke 35, tool suite 28, server-hands 22, listener 25,
transfer unit 52, transfer wire 15, input smoke 31, chatd 38,
session 25, panels 54, **perms 176** (was 139 at the F-09/F-10
landing; the F-01 section adds the five classes, near-miss
fall-throughs, and the type_text count/no-count prompts),
settings 103, **app surfaces 146** (the F-01 section adds the
parser, indicator, tooltip, and extended-menu checks, including
the malformed-live cases that must stay unknown), voice 49.

Pre-existing bench noise, recorded for honesty: the settings
and surfaces compiles print -Wformat-truncation warnings from
app/config.c (untouched by this crew; both suites pass). They
predate this branch and are not an F-01 regression.

## Proven / not proven (kept distinct)

- Bench-verified: the perms class derivation and prompt text,
  the status parser's exact-shape discipline (including that
  no malformed payload can read as live), the indicator
  view-model for every state, the tray tooltip and extended
  menu model, and warning-clean native + Windows cross builds
  of all of it, with the full pre-existing suite green.
- Implemented, not bench-provable: the live poll loop, the
  banner's on-screen rendering, and the tray menu as actually
  opened on a Windows desktop. The bench has no Windows
  desktop; the Win32 halves are compiled warning-clean in the
  cross build and follow the U-13/U-15 patterns already in the
  tree, but they have never run. No bench claim is made for
  them.
- Deliberately not done: no panels.c changes (a browser crew
  holds that file on its own branch); the Activity view shows
  input activity only through the journal and cards it already
  has. No new files, so build.bat / CMakeLists.txt need no
  coordinator edit for this branch.

## Workstation list (JD / Cortana, at the desk)

1. Build with build.bat (MSVC; the bench proves MinGW only),
   Connect, and run one gated input call (mouse_move) from the
   agent side: while it acts, the banner must light red naming
   mouse_move, and the tray tooltip must name the live tool.
   Between calls the banner should drop to idle-absent once a
   poll lands.
2. The yield at the desk: touch the local mouse or keyboard,
   then send a gated input call; it must refuse server-side,
   and the next poll must show the yielded banner (accent,
   "local hands have control").
3. The tray panic stop exercised: right-click the tray icon
   mid-session, choose "Panic stop: stop remote input
   (tether.stop)"; confirm the card explains the stop, the
   banner shows the stopped level, the tray item becomes the
   disabled "already engaged" label, tether.stop exists in the
   data directory, and the server exits before its next
   request. Clear it by deleting tether.stop by hand, as
   designed.
4. The permission cards: in ask-first mode, refuse-path one
   call of each input tool and confirm each card names its own
   class (not shell_exec), and that the type_text card shows
   the character count and no typed content.
5. Honest unknown: Connect to a server build without the input
   tools wired and confirm the quiet "status unknown" strip
   shows while connected, and nothing anywhere claims live.

## Vocabulary

Landed: the perms input classes and prompt lines, the
input_status parser and indicator view-model, the tray
extension (tooltip, extended menu, panic-stop item), and the
main.c poll/paint/command wiring, on branch
`phase4/input-app` (3fa011e, 1c9e78c, 0207002, plus this note).
Implemented: the Win32 poll loop, banner rendering, and tray
menu behavior, compiled warning-clean for Windows, not run on
a desktop. Bench-verified: class derivation, prompt text,
parser discipline, view-model states, and the full build-check,
all at compile and unit level. Incomplete: every workstation
item above; JD seeing the indicator light while a gated input
call acts is the real proof and is not claimed here.
