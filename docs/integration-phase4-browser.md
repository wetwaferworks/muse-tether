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

### F-13. Browser downloads: LANDED (bench-verified)

- server/core.c/h: `browser_downloads_root=<dir>` is parsed
  with the file_root family, canonicalized at load, and appended
  to `file_roots` when a slot remains and it is not already a
  root; `browser_downloads_is_root` records whether it joined.
  A root that cannot be resolved confers no access. The starter
  tether.conf documents the key.
- No new path machinery exists: list_dir / read_file / transfer
  tools reach downloads through the unchanged confinement path.
- Bench-verified end to end by tests/smoke-browser.sh (6
  checks): listing and reading a downloaded file under
  always-allow; confinement still refusing outside every root;
  ask-first refusing a downloads read without a grant and
  leaking no content; an exact grant passing exactly that read.
- The inbound-transfer semantics hold by construction: reads
  are gated and journaled by the existing dispatch, read_file's
  1 MiB cap applies, and no code path executes a downloaded
  file (run_build runs only config-named builds; the browser
  tools launch only the configured browser program).

### F-12. Per-agent browser profiles: LANDED (bench-verified), one surface deferred

- Definitions: `browser_profile.<name>=<user-data dir>` lines
  in tether.conf, parsed in server/core.c into
  TetherConfig.browser_profiles (max 8); `browser_exe=<path>`
  names the browser program.
- Pure logic in server/browser.c: name validity (a valid name
  can never be a path), lookup (invalid names never resolve),
  and the shared-dir isolation check. browser_status lists the
  profiles and prints a `profiles_warning` line when two
  profiles share one user-data dir.
- Selection: stored in tether-app.conf under key
  `browser_profile` through app/config.h
  (app/browser_panel.c: mt_browser_profile_get/set_selected),
  outside the session files; invalid names are refused and
  write nothing; empty clears to the default profile.
- Bench-verified in tests/test_browser.c (the F-12 checks
  within its 61): validity, lookup, shared-dir detection,
  selection store/read-back/refusal/clear.
- DEFERRED to the coordinator (not landed here): the Settings
  surface row that calls the two selection functions. Reason:
  app/settings.c is the likeliest collision with the
  input-control crew's in-flight app footprint, and this
  charter requires the app edits to stay separable. The exact
  snippet is in section 6. Isolation at the browser itself
  (separate user-data dirs actually separating cookies) is a
  workstation verification item: it follows from the launch
  argument, which is compile-verified only (see F-11).

### F-11. Browser the agent can drive: PARTIAL (open implemented, inspect/act incomplete)

- server/browser.c/h: five tools (browser_open, browser_status,
  browser_inspect, browser_act, browser_takeover) with the
  fragment + tool_call registration pattern of transfer.c;
  every action class gated with its own subject (section 2's
  table); typed text never in a subject, summary, or result.
- browser_status: LANDED and bench-verified: it reports the
  Tether-side state (open/closed, URL, profile, takeover,
  downloads root + root membership, browser_exe, profiles,
  the actuation limit) and always answers, including during a
  takeover.
- browser_open: IMPLEMENTED, compile-verified only. Windows:
  CreateProcessA (direct argv, no shell) with the configured
  browser_exe and the profile's `--user-data-dir`, or the
  system URL handler when no exe is configured (result text
  states the profile was not applied in that case). URL rule
  (http/https, host required, no spaces/quotes) and profile
  resolution are bench-verified in the unit test; the launch
  itself cannot be exercised on this bench (no Windows
  desktop, no browser), and on the bench the tool answers
  honestly unavailable after gate and takeover checks.
- browser_inspect / browser_act: INCOMPLETE, deliberately.
  Reason: the chosen mechanism (CDP over a WebSocket) is the
  only candidate that makes inspection real, and this bench
  has no browser or DevTools endpoint to verify a CDP client
  against; composing actuation from F-01/F-09/F-02 was
  rejected in the design as blind. Both tools run their full
  gate + takeover discipline (bench-verified, subjects
  recorded) and then report the layer not landed, on every
  platform, taking no action. The OpenBot run_script
  equivalent is likewise not adopted in this landing.
- Gate discipline bench-verified: ask-first fails closed per
  subject with the subjects recorded in
  permission-requests.log; an invalid URL is refused before
  the gate and records nothing.

### U-07. Browser panel: LANDED as a model (bench-verified); window wiring is the coordinator's

- app/browser_panel.c/h (new files only; no existing app file
  edited): MtBrowserState parse of the browser_status text,
  display-line formatting (including the explicit "Page
  content: not shown (no embedded renderer)" line), and the
  Take over / Resume hit-rect logic in the panels.c idiom.
- Bench-verified in tests/test_browser.c (the U-07 checks
  within its 61) and cross-compiled with the app.
- The window wiring (rail entry, paint through draw.h,
  forwarding clicks, issuing the tool call a click asks for)
  is the coordinator's step; snippet in section 6.

### U-11. Takeover half: LANDED (bench-verified)

- State in server/browser.c: takeover pauses browser_open,
  browser_inspect, and browser_act (refusal text names the
  takeover and the explicit resume); browser_status is never
  blocked; resumption is only the gated `browser_resume`
  subject via browser_takeover {action:"resume"}: no timer or
  implicit path clears it.
- Bench-verified in tests/test_browser.c: set, refusals while
  paused, status visibility during pause, explicit resume,
  act reaching its honest answer after resume.
- The rest of U-11 (forms, sign-in, timed questions) is
  F-41's row and is not claimed here.

## 4. Bench results

- tests/build-check.sh on this branch: **all passed**,
  including the new sections: browser downloads smoke
  (6 checks), browser tools native unit test (61 checks),
  server native + Windows cross-compile with server/browser.c,
  and the app Windows cross-compile with app/browser_panel.c.
  (Two -Wformat-truncation notes from the pre-existing
  app/config.c appear in this bench's fortify headers when
  config.c is in a test link; they are present on main without
  this branch's changes and are not from this crew's files,
  which compile clean.)
- Files changed: server/browser.c/h (new), server/core.c/h
  (additive browser keys), app/browser_panel.c/h (new),
  tests/test_browser.c (new), tests/smoke-browser.sh (new),
  tests/build-check.sh, build.bat, CMakeLists.txt (build
  lists), this doc. NOT touched: server/tools.c,
  server/dispatch.c, app/agent.*, server/chatd*, app/settings.c,
  app/panels.c, docs/CHAT-SPAN.md.

## 5. Workstation list (for JD's machine; reported, never assumed)

1. Wire section 6 into tools.c and the app window; rebuild
   with build.bat.
2. Set browser_downloads_root to the real browser's downloads
   folder and browser_exe to the browser program in
   tether.conf; add one browser_profile line; confirm a real
   download is listable/readable through the app.
3. Exercise browser_open on the desktop: page opens under the
   named profile's user-data dir; sign in; restart the
   browser; confirm the sign-in persisted in that profile and
   not in the default profile (the F-12 isolation check only
   a real browser can settle).
4. The CDP actuation layer (inspect/act) needs a workstation
   browser with a DevTools endpoint to develop and verify
   against; it is the named follow-on for F-11, not a bench
   claim.

## 6. Coordinator wiring (exact snippets)

server/tools.c (following the transfer pattern at its end):

```c
#include "browser.h"
```

In tether_tool_call, before the final `return -1;`:

```c
    /* Phase 4 F-11/F-12/F-13/U-11: the browser tools route to
     * browser.c, which carries their gate subjects, takeover
     * discipline, and journal summaries. */
    {
        int brc = tether_browser_tool_call(cfg, origin, name, args,
                                           text_out, summary,
                                           summary_len);
        if (brc != -1) return brc;
    }
```

In tools/list: merge TETHER_BROWSER_TOOLS_JSON's array entries
into TETHER_TOOLS_JSON's array (same merge the transfer
fragment needs), or dispatch tools/list to the fragment when
the caller asks; tether_browser_register() returns 5.

app/settings.c (the deferred F-12 row, when the input crew's
footprint has landed): a profile row whose value is
mt_browser_profile_get_selected() and whose edit path calls
mt_browser_profile_set_selected(name), refusing (with the
status line) when it returns 0. No other settings change is
needed; the selection is already stored through app/config.h.

app/main.c (U-07 wiring): add a rail view for the browser
panel; on paint, refresh MtBrowserState by parsing the latest
browser_status result text with mt_browser_state_parse, lay
out with mt_browser_panel_layout, draw mt_browser_format_lines'
lines plus a button labeled "Take over" / "Resume" per
state.takeover; on click, mt_browser_panel_click's result maps
to issuing browser_takeover {action:"takeover"} or
{action:"resume"} through the normal tool path.

## 7. Addendum (2026-12-14, crew/browser-cdp): the CDP actuation layer, landed

This section supersedes section 3's F-11 state and section 5's
item 4. The scoped first landing above stands as history; what
follows is the follow-on it named.

### What was built (all inside server/browser.c)

A Chrome DevTools Protocol client in pure C, from the public
protocol specs only:

- **Discovery:** HTTP GET `/json/version` on the endpoint,
  yielding `webSocketDebuggerUrl`.
- **WebSocket (RFC 6455), hand-rolled:** the upgrade handshake
  with `Sec-WebSocket-Accept` verified against a from-spec
  SHA-1 (FIPS 180-1) + base64 (RFC 4648) implementation; client
  frames masked; server frames reassembled across
  fragmentation; ping answered with pong. The frame parser's
  state **persists across reads**, so a read that times out
  mid-frame loses nothing (see "bench lessons").
- **Session:** `Target.getTargets` (first page target, or
  `Target.createTarget` when none), `Target.attachToTarget`
  in flatten mode, then `Page.enable` / `Runtime.enable`, and
  `Browser.setDownloadBehavior` (behavior allow, events
  enabled, `downloadPath` = the F-13 root when configured).
- **Endpoint:** default `127.0.0.1:9222`; overrides
  `MUSE_TETHER_CDP_PORT`, then `MUSE_TETHER_CDP_ADDR`
  ("host:port" or bare host), the listener.c test-hook idiom.
  No new tether.conf keys and no new tool names: the existing
  schema's surface is unchanged.

### The tools, now real

- **browser_open:** unchanged gate subject, URL rule, profile
  resolution, and takeover check. Then: if a DevTools endpoint
  answers, attach and `Page.navigate` (the result names the
  endpoint; with a named profile it states plainly that the
  profile selection is Tether-side when attaching to an
  already-running endpoint, and that the profile's user-data
  dir applies when the Tether launches the browser). If no
  endpoint answers, the Windows launch path runs as before,
  now carrying `--remote-debugging-port=<port>` (so the
  launched instance is the driven one),
  `--user-data-dir` for the profile, and
  `--download-default-directory` for the F-13 root, and polls
  the endpoint briefly so the next call can act. Off Windows
  with no endpoint, the honest unavailable answer stands.
- **browser_inspect:** after the same checks, one
  `Runtime.evaluate` snapshot: title, final URL, ready state,
  a whitespace-collapsed visible-text excerpt (1500 chars),
  and up to 40 interactive elements with the simplest selector
  naming each (`tag#id`, `tag[name=...]`, `tag.class.chain`)
  and a label (an input's current value, else its text).
- **browser_act navigate:** `Page.navigate`, bounded wait for
  `Page.loadEventFired`, `errorText` reported plainly,
  `g_url` updated from `location.href` (redirects land where
  they land, and the result says the final URL).
  **click:** evaluate resolves the selector (a missing element
  is a plain refusal, no action), scrolls it into view, clicks
  it. **type:** evaluate focuses the element, then
  `Input.insertText` delivers the text at the protocol level;
  the text remains absent from subjects, summaries, and
  results (byte count only), as before.
- **browser_status:** the actuation line now reads
  `actuation: devtools-cdp`, followed by `cdp_endpoint:` and
  `cdp_connected:` lines and one `download:` line per tracked
  download (`download: <file> <state> <received>/<total>
  bytes`). The U-07 panel parses `cdp_connected` and shows a
  "DevTools: connected (CDP)" line; unknown lines were already
  ignored by its parser, so older panels degrade gracefully.
- **F-13 completion:** `Browser.downloadWillBegin` /
  `downloadProgress` events (the Page-domain spellings are
  handled too, and its terminal state "complete" is
  normalized to "completed") update the tracked table on
  every pumped message; `browser_status` drains queued events
  before reporting. Downloads land in the configured root via
  `setDownloadBehavior`'s `downloadPath`; the F-05 tools read
  them from there as before. No downloaded file is executed
  by any code path, as before.
- **Takeover (U-11) and gates:** untouched. Every action class
  keeps its subject; the ask-first refusal still precedes any
  endpoint contact (the smoke proves a refused open attaches
  to nothing).

### Bench lessons (found by the live proof, recorded honestly)

1. **A zero-timeout drain reads nothing.** The event pump
   originally polled with a 0 ms timeout, which only ever saw
   bytes already copied into the userspace buffer, never bytes
   still in the socket: download events sat unread between
   calls. The pump now polls briefly (120 ms) per message.
2. **A timed-out read must not consume.** The first frame
   parser dropped partially-read frames on timeout,
   desynchronizing the stream and silently eating later
   messages. The parser state is now fully resumable.
3. **Download behavior applies on the browser's own clock.**
   Against the bench Chromium, a click issued in the same
   instant as `Browser.setDownloadBehavior` could still land
   in the browser's default directory; paced by ordinary tool
   calls (as in the smoke), the configured root applies. The
   Tether sets the behavior at session start (browser_open),
   which in real use precedes any download by whole
   interactions; the smoke's pacing reflects that.
4. **The bench Chromium is a hardened build.** It refuses to
   start without its WebGL domain-policy switches, and its
   Local Network Access checks refuse even DevTools-initiated
   navigations to a loopback test server
   (`ERR_BLOCKED_BY_LOCAL_NETWORK_ACCESS_CHECKS`;
   `--disable-features=LocalNetworkAccessChecks` did not lift
   it). The smoke therefore launches its throwaway instance
   with `--ip-address-space-overrides` for the test server's
   own endpoint and a minimal valid WebGL policy file. Both
   are properties of the bench harness, not of the Tether or
   of real browsing; ordinary pages are unaffected.

### Bench verification (this addendum)

- tests/test_browser.c: 70 checks (was 61): the RFC 6455
  worked example for Sec-WebSocket-Accept, endpoint
  resolution (default, port override, host:port, bare host),
  the new status lines, the U-07 parse/format of the CDP
  line, and the previous suite re-based on a deliberately
  dead endpoint (127.0.0.1:9) so the honest no-endpoint
  answers are exercised deterministically.
- tests/smoke-cdp.sh (new, wired into build-check.sh): a real
  Chromium 158 headless on the bench plus a local page server,
  driven end to end through the server binary: open, status,
  inspect (title/text/elements), click and its visible
  effect, type and the value read back, navigate to a second
  page, a download tracked to `completed` in status with the
  file verified in the downloads root, takeover pausing act
  and the gated resume restoring it, and ask-first refusing
  an open with the gate intact. 19 checks, all passing. On a
  bench with no Chromium the script SKIPs and build-check
  reports the skip rather than a pass.
- tests/build-check.sh run to completion on this branch,
  including the Windows cross-compile of the new socket code
  (ws2_32 was already in the server's link line).

### Per-ID state after this addendum

- **F-11: LANDED** (bench-verified against a real endpoint).
  Still not adopted: an OpenBot-style `run_script` equivalent
  (arbitrary page script remains unadopted, as section 1
  recorded; inspect's snapshot is a fixed expression, and
  click/type are the only evaluations).
- **F-12: LANDED**, with the endpoint semantics stated above:
  a named profile's user-data dir binds at Tether launch;
  attaching to an owner-started endpoint browses under
  whatever profile that instance runs, and browser_open says
  so rather than claiming isolation it did not create.
- **F-13: LANDED**, now including live download tracking in
  browser_status (previously: the root and read-back only).
- **U-07: LANDED**, plus the DevTools connection line.
- **U-11 takeover half: LANDED**, unchanged, and re-verified
  live by smoke-cdp (takeover pauses a CDP-backed act; the
  gated resume restores it).

### Workstation list (updated)

1. Rebuild with build.bat (the coordinator's tools.c wiring
   from section 6 is already how dispatch reaches these
   tools; no new wiring is needed for this addendum).
2. Set browser_exe to Edge or Chrome and start (or let
   browser_open launch) the browser; the default endpoint
   9222 applies. To drive a browser the owner starts by hand,
   start it with `--remote-debugging-port=9222`.
3. Exercise the F-12 isolation check from section 5 item 3
   on the desktop (sign-in persisting per profile) — still a
   workstation-only verification.
4. Known limit, stated plainly: the Tether attaches to the
   first page target the endpoint reports. Multi-tab
   selection is not in the tool schema and was not invented
   here.
