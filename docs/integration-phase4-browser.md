# Phase 4, browser: integration note (F-11, F-12, F-13, U-07, U-11 takeover)

Crew: Phase 4 browser. Branch: phase4/browser, from main
837e0c9 (verified by ls-remote at dispatch; main had not moved).
Area: server/browser.c/h (new), the browser keys of
server/core.c/h (additive), app/browser_panel.c/h (new), build
lists, tests, this doc. server/tools.c and server/dispatch.c are
NOT edited: the coordinator wires the registration fragment in
section 6. app/agent.*, server/chatd*, docs/CHAT-SPAN.md are not
touched. App files touched: NONE existing; two new files only
(app/browser_panel.c/h), so this branch stays separable from the
input-control crew's app footprint.

Vocabulary used exactly: **landed** = built and bench-verified;
**implemented** = code complete, compile-verified, not exercised
on the bench; **incomplete** = not built, reason stated.

## 1. Re-check of the OpenBot public docs (per the map's honest-limits instruction)

Re-checked 2026-12-13 against the OpenBot README at
github.com/nightly-labs/openbot (the map's own source). Findings
against the row IDs:

- **F-11: confirmed, with two refinements.** The README confirms
  "a persistent embedded browser that agents can open, inspect,
  and control." Refinements the map did not carry: (a) the
  embedded browser is a sandboxed WebContentsView running in a
  separate Electron session that cannot reach the app's own
  interface surface (`window.openbot`) or managed local
  attachments; (b) the browser tool surface includes multi-step
  script execution (`openbot_browser.run_script`). Neither
  changes the Tether ruling: the Tether reaches the workstation's
  own browser through gated tools and grows no embedded renderer.
  The Tether also does NOT adopt a run_script equivalent in this
  landing (see section 2: arbitrary page script is an actuation
  class this bench cannot verify, and it is the broadest possible
  gate subject; it is recorded incomplete, not silently dropped).
  One contrast worth recording: OpenBot's README warns its agents
  run with `danger-full-access` and `approvalPolicy: never`,
  controlling the browser without per-action confirmations after
  first-launch consent. The Tether's ADAPT ruling is the opposite
  shape on purpose: every browser action class is its own gate
  subject (section 3).
- **F-12: confirmed.** The README confirms per-agent browser
  state and "persistent per-agent sessions or named profiles
  inside a sandboxed browser"; its test list describes the shared
  profile, an agent's own session, a named profile, and deletion
  of a named profile, with the choice surviving a restart. The
  map's isolation rules stand as written.
- **F-13: confirmed.** Downloads land in `~/OpenBot/Downloads`,
  a dedicated folder under the app's data directories, exactly
  as the map's point 2 states.

No map fact was overturned; the two F-11 refinements above are
the corrections/additions recorded against that row ID.

## 2. Design (written before code, per charter)

### The mechanism question

The map binds the shape: the workstation's own browser reached
through gated tools (open, inspect, act); no Electron-style
embedded renderer; pure C stands. Three candidate mechanisms
were weighed for driving that browser from pure C on Windows:

1. **A Tether-launched Chromium-family instance with a named
   user-data dir, driven over the DevTools protocol (CDP).**
   Profiles fall out naturally (`--user-data-dir` per profile,
   F-12), downloads can be directed (`--download-default-directory`
   or the CDP Browser.setDownloadBehavior call, F-13), and
   inspect/act are real DOM operations, not coordinate guesses.
   Cost: a WebSocket client plus a CDP message layer in pure C.
   The bench has no Windows desktop and no browser instance to
   exercise any of it against, so this layer cannot be
   bench-verified here at all.
2. **Compose browser actions from F-09/F-02/F-01-class tools**
   (focus the browser window, capture the screen, send input).
   Every piece exists, but the composition is blind: without a
   DOM, "click the sign-in button" is a coordinate hope, the
   inspect half of F-11 does not exist at all, and a misclick
   lands in whatever window has focus. Building F-11 on this
   would claim a capability the system does not have.
3. **Scoped first landing (CHOSEN).** Land everything that is
   real today, honestly bounded:
   - F-13 whole (config root; the F-05 tools already list and
     read, capped and journaled).
   - F-12's buildable half: named profile definitions in
     tether.conf, selection stored in the app config outside the
     session files, pure selection/validation logic, natively
     tested.
   - F-11's open half on Windows: launch the configured browser
     (or the system default) as a direct argv process (no shell)
     with the selected profile's user-data dir and the URL, and
     keep the Tether-side page state (current URL, profile,
     open/closed, takeover) that the tools and the U-07 panel
     report. The launch is implemented and compile-verified;
     it cannot be bench-exercised (no Windows desktop here) and
     is labeled implemented, not landed.
   - F-11's inspect/act over CDP: **incomplete, deliberately.**
     The tools exist with their final gate subjects and the
     takeover check, and answer honestly that the DevTools
     actuation layer is not landed, on every platform, rather
     than pretending. CDP remains the chosen mechanism when it
     lands (candidate 1), because it is the only one of the
     three that makes inspect real. The WebSocket/CDP client is
     the one named missing piece; it needs a workstation browser
     to verify against, which is a workstation-list item, not a
     bench claim.

### Gate subjects (each action class its own subject)

| Tool / action | Subject |
| --- | --- |
| browser_status | `browser_status` |
| browser_open | `browser_open <url>` |
| browser_inspect | `browser_inspect` |
| browser_act navigate | `browser_act_navigate <url>` |
| browser_act click | `browser_act_click <selector>` |
| browser_act type | `browser_act_type <selector> (<n> bytes)` (text never in the subject, summary, or journal) |
| browser_takeover (pause) | `browser_takeover` |
| browser_takeover (resume) | `browser_resume` |

Order of operations follows systools.c: build the subject, check
the gate, check takeover, then act. A refusal at any step is a
plain error in the result; dispatch journals the call like every
other.

### U-11 takeover semantics (the takeover half of U-11)

State lives in the browser tool layer (server/browser.c), one
instance per server process:

- `browser_takeover {action:"takeover"}` sets the paused flag.
  While set, browser_open, browser_inspect, and browser_act
  refuse with a plain takeover message (after their own gate
  passes, so the attempt is journaled under its own subject).
- `browser_takeover {action:"resume"}` clears it. Resumption is
  explicit: no timer, no new-page event, and no agent call other
  than the gated resume clears the flag. browser_status is never
  blocked by takeover, so the user and the agent can always see
  the state.
- The U-07 panel shows the flag and carries the Take over /
  Resume affordance (app-side state formatting; the window
  wiring is the coordinator's, section 6).

The rest of U-11 (forms, sign-in prompts, timed questions) is
F-41's card family, another crew's row; only the takeover half
is in this charter and only that half is claimed here.

### F-13 downloads semantics

- New tether.conf key `browser_downloads_root=<dir>`, in the
  file_root family: at config load the directory is
  canonicalized and appended to the configured file roots (when
  a root slot remains), so list_dir / read_file / the transfer
  tools reach downloads with **no new path machinery**, exactly
  as the map's mechanism states. The path is also kept on the
  config (`downloads_root`) so browser_status can name it.
- A download is an inbound transfer in the journal's terms: it
  arrives through the browser, is listable/readable through the
  gated, journaled F-05 tools (read_file's 1 MiB cap applies),
  and **no Tether code path executes a downloaded file**:
  run_build runs only config-named builds, and nothing in the
  browser tools launches anything from the downloads root.
- If all 8 root slots are already used by file_root lines, the
  downloads root confers no access and browser_status says so
  plainly (fail closed, never silent widening).

### F-12 profile semantics (adopted from the map, stated as design)

- Definition: `browser_profile.<name>=<user-data dir>` lines in
  tether.conf; optional `browser_exe=<path>` names the browser
  program (absent = the system default browser is asked to open
  the URL, without a user-data dir, and browser_open says the
  profile could not be applied in that case rather than
  pretending isolation).
- Names are a conservative charset (letters, digits, `-`, `_`,
  `.`; no separators, no leading dot), so a name can never be a
  path. A definition whose directory is empty is not a profile.
- Selection: one selected profile name, stored in the app
  config (tether-app.conf key `browser_profile`) through
  app/config.h, **outside the session files**, so it survives
  restarts and never bleeds into a session export. Selection
  logic (parse, lookup, validate, resolve the effective
  user-data dir) is pure C in server/browser.c and mirrored for
  the app surface by app/browser_panel.c; both are natively
  tested.
- Isolation rules (the map's, adopted whole as stated
  semantics): each profile's cookies and site storage live only
  in its own user-data dir; profiles never share a dir (two
  names resolving to the same canonical dir is a configuration
  error the loader reports in browser_status); clearing or
  deleting one profile touches no other; the default (no
  selection) is the browser's own default profile, never another
  named profile's dir.
- The Settings *surface* row for picking the profile is NOT
  edited into app/settings.c on this branch: another crew holds
  a small app/ footprint in flight and settings.c is the likeliest
  collision. The selection storage and logic land here; the
  exact settings.c snippet is in section 6 for the coordinator.

### U-07 panel

app/browser_panel.c/h (new): the panel-side model for the
browser panel. It parses the browser_status tool's text into a
typed state (open/closed, URL, profile, takeover, downloads
root), formats the display lines, and carries the Take over /
Resume hit logic in the panels.c idiom (hit rects recorded at
paint/format time, clicks answered from them). It never renders
a web view: it shows the page state the tools report, which is
what the map's U-07 ADAPT asks for under the no-embedded-renderer
ruling. Window wiring (a rail entry + forwarding paint/click)
is the coordinator's step, section 6; the module is natively
unit-tested and cross-compiles with the app.

## 3. Per-ID landed state

(Filled in at landing; see the final section of this doc as
committed with the code.)

## 6. Coordinator wiring (exact snippets)

(Filled in at landing.)
