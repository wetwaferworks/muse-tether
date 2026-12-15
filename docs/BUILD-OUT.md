# Muse Tether: Full Agentic Workspace Build-Out

Status: campaign spec, December 13, 2026. JD's direction, verbatim in
substance: "Go full swarm mode and build out the full feature status.
Look at the OpenBot repo and build out this app to be a full agentic
workspace. We need to get it going." And: "You can use Eagle Ear C for
integration of voice commands and voice dictation."

This document is the contract for the build-out crews. Where it names
an API, that API is the integration seam: crews code to it, the
coordinator wires it into the window, and the tree is never left
broken between integrations.

## 0. Ground rules (no exceptions)

- **Clean room.** OpenBot (github.com/nightly-labs/openbot) is studied
  for its feature surface and its look only: what it does, how its
  workspace is organized, its palette. No code is copied, no
  architecture is lifted wholesale, and there is no JavaScript and no
  Electron anywhere in this product. Everything is pure C, Win32,
  Direct2D/DirectWrite through the house draw layer (app/draw.h).
- **One pen per file.** Each area owns its files exclusively (section
  9). app/main.c, the build files (build.bat, CMakeLists.txt,
  tests/build-check.sh), and this document are the coordinator's pen.
  A crew that needs another area's files stops and reports; it does
  not reach across.
- **No fake Muse replies, ever.** Anything the app cannot yet do is
  stated in an honest status card in the app's own voice.
- **The permission model is never weakened.** Ask-first fails closed.
  Grants are the only allow path. The journal records everything.
- **Honesty in verification.** Bench proof is MinGW cross-compile,
  the smoke suite, and native unit tests where a module is separable.
  Windows runtime proof belongs to JD's workstation and is reported
  as awaiting it, never assumed.

## 1. Where the app stands (Phase 1.1, main 74957bc)

- Borderless Win32 window, house draw layer, visible window controls,
  DPI-correct layout at 100/125/150 percent.
- Connect spawns tether-server.exe over anonymous pipes and speaks
  MCP-over-stdio (newline-delimited JSON-RPC); the four tools
  (shell_exec, repo_status, machine_status, read_journal) list in the
  rail and answer as cards. shell_exec honors the server's permission
  model exactly; ask-first refusals surface as the refusal text.
- Check for updates: fetch, fast-forward pull, rebuild, relaunch,
  with rollback to the previous binary on build failure.
- The server's state lives in one data directory: tether.conf
  (server config), grants.txt, permission-requests.log,
  tether.journal, tether.stop (kill switch). The app keeps
  tether-app.conf and app.journal in the same directory.

## 2. The OpenBot feature surface, mapped

OpenBot's surface (from its README and repository, December 2026),
and the Tether disposition of each item. "Mapped" means the Tether
area that delivers the equivalent for one tethered Muse.

| OpenBot surface | Tether disposition |
| --- | --- |
| Persistent agent with its own session and conversation | Area A: one configured agent process, persistent sessions on disk |
| Multiple agent runtimes (12 CLIs) in one desk | **Not adopted.** See section 3, the multi-agent flag |
| Per-agent workspace directory | Area D: files panel over the configured repo directory |
| FIFO message queues, pause/resume/cancel, crash-safe | Area A: stop/interrupt now; queueing noted as future work |
| Agent-to-agent messages, reactions, images, file transfers | Images: Area C. Agent-to-agent: not adopted (one Muse) |
| Shared channel chats, delegation, task ownership | Not adopted (one Muse); sessions list covers the history need (Area D) |
| Embedded browser agents can control | Not adopted in this campaign |
| Ask about the screen (hotkey screenshot Q&A) | Not adopted in this campaign; image attach (Area C) is the manual form |
| Computer Use driver | Not adopted |
| Per-agent model/settings panels | Area F: settings for the one agent process, repo, permissions |
| Context monitoring and compaction | Not adopted in this campaign (the agent process owns its context) |
| Local data, privacy-safe diagnostics export | The journals are already local and readable (Area D viewer) |
| Provider sign-in reuse (the CLI's own login) | Area F: Sign in button opens the official Muse login page; the app never handles credentials (plan section 14) |
| Dark desktop workspace look, left rail, cards | Already the Tether look; Area F refines the palette |
| Agents run with danger-full-access, approvals never | **Deliberately not adopted.** Tether keeps ask-first by default; always-allow is the owner's explicit choice. This divergence is intentional and permanent |

## 3. The multi-agent flag (read this before designing anything)

OpenBot's core is a roster: many agent runtimes alive at once, each
with its own workspace and session, messaging each other, sharing
channels with delegation. **That is an architecture change, and it is
not in this campaign.** JD's scope amendment (plan section 17) widens
the app into a full agentic workspace around the tethered Muse; it
does not silently adopt a multi-agent process model.

Concretely, for this campaign:

- There is exactly **one** configured agent process at a time
  (agent_command in the app config). Sessions are conversations with
  that one agent.
- The config schema keeps agent_command singular. A future agents
  list is noted here so nobody mistakes the singular for an accident,
  but no crew builds roster UI, agent-to-agent routing, or channel
  delegation.
- If a crew believes a feature genuinely requires multi-agent
  support, it stops and flags it in its report instead of building it.

## 4. The conversation layer (Area A): v1 transport decision

The app already spawns processes over pipes (Connect, self-update),
so v1 uses the same discipline for the agent:

- **Configuration.** `agent_command` and `agent_args` in
  tether-app.conf (read through app/config.h, section 8), plus
  `agent_mode` = `oneshot` (default) or `session`.
- **Oneshot mode (the v1 default, required).** Each user message runs
  the agent command once: the message is written to the process's
  stdin (and appended as the final argument when `agent_args`
  contains the token `{prompt}`), stdout streams into the in-progress
  assistant card line by line, stderr streams into dim activity
  lines, and the card completes when the process exits. The exit code
  is shown honestly when it is not zero. This works with any CLI that
  answers one prompt per run (for example a model CLI in print mode)
  and with trivial scripts, which is what the bench can prove.
- **Session mode (specified, stretch).** One long-lived process: the
  app writes the message plus a newline to its stdin, and streams
  stdout into the card until the process prints the end-of-turn
  marker (config `agent_turn_marker`, default a line containing only
  `<<tether-turn-end>>`) or the stream goes quiet for
  `agent_idle_ms` (default 1500). If session mode cannot be landed
  cleanly in this campaign, Area A reports it incomplete rather than
  shipping it fragile.
- **Stop.** A Stop control kills the in-flight agent process (and
  only that process). The partial card is kept and marked stopped.
- **Tool activity inline.** While the tether server is connected, the
  rail tools remain directly clickable as today. When the agent
  process emits lines, they are conversation, not tool calls: v1 does
  not parse agent output for tool invocations. The mediation design
  (the agent's own tool calls routed through the tether server, for
  example by handing an MCP-capable agent a generated config that
  points at tether-server.exe) is the v2 direction and is recorded
  here, not built.
- **No agent configured.** The current honest status card remains,
  extended to name the remedy: set agent_command in Settings.
- **Persistence.** Every turn is appended to the active session file
  at send time and at completion, so a crash mid-turn loses nothing
  already written (see section 5).

## 5. Sessions (Area A owns the store; Area D owns the list UI)

- Storage: `<data dir>/sessions/`, one file per session named
  `<yyyymmdd-hhmmss>-<slug>.jsonl`, plus the store keeps the active
  session id in tether-app.conf (`active_session`).
- Format: one JSON object per line, UTF-8:
  `{"ts":"...","role":"user|assistant|tether|tool","label":"...","text":"...","image":"<file name or empty>"}`
  Images are stored as files beside the session
  (`<session base>.img<N>.<ext>`) and referenced by name (Area C).
- API (app/session.h), the contract Area D codes against:

```c
typedef struct {
    char id[64];        /* file base name without .jsonl */
    char title[96];     /* first user line, trimmed, or "New session" */
    char updated[32];   /* ISO UTC of last turn */
    int  turns;
} MtSessionInfo;

/* List sessions, newest first. Returns count (<= max). */
int  mt_session_list(MtSessionInfo *out, int max);
/* Create a new empty session; writes its id into out_id. */
int  mt_session_create(char *out_id, size_t out_len);
/* Load all turns of a session into memory (caller frees with
 * mt_session_free). Roles and kinds match the file format. */
typedef struct {
    char role[16]; char label[64]; char *text; char image[128];
} MtSessionTurn;
int  mt_session_load(const char *id, MtSessionTurn **out, int *count);
void mt_session_free(MtSessionTurn *turns, int count);
/* Append one turn to a session file (created when missing). */
int  mt_session_append(const char *id, const char *role,
                       const char *label, const char *text,
                       const char *image);
```

- The store is platform-neutral C (stdio only) so it is natively
  unit-tested on the bench (tests/test_session.c).

## 6. Voice (Area B): Eagle Ear C behind a swappable module

- Engine: Eagle Ear C (github.com/wetwaferworks/eagleear-c), JD's
  pure-C Windows speech-to-text (Parakeet TDT 0.6B v2 on CPU; WASAPI
  microphone and streaming dictation in the same library; plain C ABI
  in include/eagle_ear.h; MIT code; model weights are NOT in that
  repo and keep their own CC-BY-4.0 license).
- Integration shape: app/voice.c loads the Eagle Ear DLL at runtime
  (LoadLibraryW + GetProcAddress for the ee_* entry points it uses)
  and declares the prototypes itself, following the published header.
  Runtime loading is what makes "engine absent" a normal state
  instead of a link failure. One engine per process, called from one
  thread, per the header's threading contract: the voice module owns
  a worker thread that runs the mic loop and the dictation calls and
  posts events to the window.
- Surface:
  - Dictation toggle: a Mic button in the input area (and
    Ctrl+Alt+Space while the window is focused) starts dictation,
    and the same click again stops it; it is a click toggle, not
    push-to-talk (nothing is held). Live PARTIAL text previews in
    the input box; the FINAL phrase replaces it. The user still
    presses Send: dictation never sends on its own.
  - Voice commands: a small grammar matched on the final phrase,
    only when the phrase begins with the wake phrase "tether"
    (config `voice_wake`, default `tether`): "tether connect",
    "tether disconnect", "tether run machine status" (and the other
    tool names, spaces for underscores), "tether check for updates",
    "tether send" (sends the current input text), "tether stop".
    A matched command is announced as a card before it runs.
    Unmatched phrases are dictation, never commands.
  - Degradation: no DLL, no model, or no microphone each produce
    one plain status card naming what is missing and the remedy;
    nothing crashes and the rest of the app is unaffected. The
    report is staged, not generic: a DLL that was not found, one
    that is present but would not load, and one that loaded but
    lacks an export get different lines (the last names the
    export); a model report names the folder that was checked
    and which of model_weights.safetensors / tokenizer.model it
    lacks, and a folder set by voice_model is reported as a
    wrong-path problem. The probe checks what the engine's
    loader will look for (a *.safetensors weights file and a
    tokenizer.model), and the beside-the-app folder
    (models\parakeet-tdt-0.6b-v2 next to the executable) is
    checked directly, ahead of the engine's working-directory-
    relative default. voice_status_detail() and
    voice_model_dir() expose the specific line and the resolved
    folder to surfaces that poll, such as the first-run
    checklist.
- API sketch (app/voice.h): `voice_init(HWND notify)`,
  `voice_shutdown(void)`, `voice_start_dictation(void)`,
  `voice_stop_dictation(void)`, `voice_status(void)` returning a
  state enum (absent / no-model / ready / listening), and window
  messages WM_VOICE_PARTIAL / WM_VOICE_FINAL / WM_VOICE_COMMAND /
  WM_VOICE_STATUS carrying heap strings in the established style.
  The command matcher is a pure function
  (`int voice_match_command(const char *phrase, char *action, size_t,
  char *arg, size_t)`) so it is natively unit-tested
  (tests/test_voice.c).

## 7. Images (Area C)

- Attach: an Attach button opens the standard file picker (PNG,
  JPEG, GIF, BMP); paste from the clipboard (Ctrl+V with an image on
  the clipboard) works in the input area. Attached images show as a
  thumbnail strip above the input and are stored with the session
  when the message is sent (section 5 naming).
- Rendering: message cards draw image attachments. This needs the
  draw layer's first bitmap primitive, which Area C owns:
  `MtBitmap *mt_draw_bitmap_load(MtDraw*, const char *path_utf8)`
  (WIC decode in draw_d2d.c), `void mt_draw_bitmap(MtDraw*, MtBitmap*,
  float x, float y, float w, float h)`,
  `void mt_draw_bitmap_size(MtBitmap*, float *w, float *h)`,
  `void mt_draw_bitmap_destroy(MtBitmap*)`, declared in draw.h.
- Carriage: in oneshot mode the app appends image paths to the agent
  invocation (one `--image <path>` per image when agent_args contains
  `{images}`, otherwise the paths are listed at the end of the stdin
  message under a plain `[attached images]` heading). When neither is
  configured, the card still shows the images locally and the app
  says plainly that the agent was not given them. Honesty over magic.

## 8. Shared configuration (foundation, already on main)

app/config.c / app/config.h are the single pen for tether-app.conf:
key=value lines, comments and unknown keys preserved across writes.
Every crew reads and writes config through it; nobody parses the
file privately. Keys in use: `repo_dir` (self-update), `agent_command`,
`agent_args`, `agent_mode`, `agent_turn_marker`, `agent_idle_ms`,
`active_session`, `voice_wake`. The server's own tether.conf
(permission_mode) belongs to the server; Area E writes it through
the server's own file semantics and never through app/config.

## 9. Areas and file ownership

| Area | Owns (new unless noted) | Delivers |
| --- | --- | --- |
| A Conversation | app/agent.c, app/agent.h, app/session.c, app/session.h, tests/test_session.c | Section 4 + 5 |
| B Voice | app/voice.c, app/voice.h, tests/test_voice.c | Section 6 |
| C Images | app/image.c, app/image.h, draw.h + draw_d2d.c bitmap primitive | Section 7 |
| D Panels | app/panels.c, app/panels.h | Sessions list UI, files panel, journal viewer, activity view |
| E Permissions UI | app/perms.c, app/perms.h | Prompt surface, allow-once/forever/deny, mode switch, kill switch |
| F Settings & polish | app/settings.c, app/settings.h, app/palette.h | Config UI model, first-run checks, Sign in, shortcuts, palette |

Coordinator's pen: app/main.c, app/config.*, build.bat,
CMakeLists.txt, tests/build-check.sh, docs/, README.md, BUILDING.md.

Each crew also writes docs/integration-<area>.md on its branch: the
exact main.c hooks it needs (window messages, paint regions, click
regions, config keys, build-file source additions), written so the
coordinator can wire it without guessing.

### Panel model (how D, E, F meet the window)

The window gains a view switcher in the rail: Chat, Files, Journal,
Activity, Settings. Chat is the existing conversation surface. The
other views paint into the content region through panel functions
(`panels_paint`, `panels_click`, `panels_key` in panels.h for D's
three views; settings likewise through settings.h). Permission
prompts (E) are not a view: they appear as cards in Chat and as a
badge on the rail, because a pending grant is part of the
conversation's moment, not a place to navigate to.

## 10. Permissions UI semantics (Area E, normative)

- The server records refused ask-first shell commands in
  permission-requests.log (its format is the server's; read
  server/core.c before parsing). The app polls that file while
  connected (and on Connect) and surfaces entries it has not shown.
- **Allow once:** the app appends the exact command as a one-line
  exact-match pattern to grants.txt, re-issues the call through the
  existing tether client, then removes that line again. The grant is
  transient by construction; the journal shows the call, and the app
  journals the allow-once in app.journal. If the process dies between
  append and remove, the line is an exact-match grant for one literal
  command, which is the smallest grant that exists; the app also
  sweeps its own marked lines on startup. Marked lines carry the
  suffix comment the grants format tolerates only if the server's
  matcher ignores it: check the matcher first; if comments are not
  safe, use a companion file to remember which lines are transient.
- **Allow forever:** appends the pattern the user confirms (default:
  the exact command; editable to a prefix pattern ending in `*`,
  the server's own prefix form) to grants.txt. Permanent, owner's act.
- **Deny:** nothing is written; the refusal stands; the app remembers
  the entry as dismissed (app-side state only) so it stops nagging.
- **Mode switch:** writes permission_mode in tether.conf and tells
  the user it takes effect on the next Connect (or reconnects when
  idle). JD's install runs always-allow; the switch never changes
  the mode silently.
- **Kill switch:** a rail control that creates tether.stop in the
  data directory (path via the server's own tether_data_dir, already
  linked into the app) and says what it did. Removing the stop file
  is manual and documented, not a button, so the switch stays a
  deliberate act in both directions.

## 11. Settings, first run, polish (Area F, normative)

- Settings model: typed getters/setters over app/config for
  repo_dir, agent_command, agent_args, agent_mode, voice_wake, plus
  the permission mode read from tether.conf (write path is Area E's;
  F displays and links to it). The Settings view edits these as text
  fields with plain labels; saving writes through config and says so.
- First-run checks, each a pure function returning ok / missing /
  remedy text: server exe beside the app; agent configured
  (agent_command non-empty); repo_dir exists and is a git checkout;
  Tailscale present (the `tailscale` CLI answers, or the service is
  running); Eagle Ear DLL and model present (reported, never
  blocking). The checklist shows on the Chat view until all blocking
  items pass, and lives permanently in Settings.
- Sign in: a button that opens https://claude.ai/login in the system
  browser (ShellExecuteW). The app states plainly that sign-in
  happens in the browser and nothing returns to the app yet; the
  OAuth return flow is a later step (plan section 14).
- Shortcuts: Ctrl+Enter sends (Enter keeps its current behavior),
  Ctrl+Alt+Space dictation toggle (with Area B), Ctrl+1..5 switch views,
  Esc stops the in-flight agent run (with Area A) or cancels the
  armed shell command, as today. The list is shown in Settings.
- Palette: app/palette.h carries the refined dark palette (OpenBot's
  look as reference: near-black blue-grey surfaces, one accent,
  quiet borders), as named MtColor constants the coordinator adopts
  into main.c at integration. No crew hard-codes new colors elsewhere.

## 12. Integration order and proof

1. Foundation (coordinator): this spec + app/config on main.
2. Crews build on branches buildout/a..f in parallel, push branches.
3. Integration into main, one area at a time, in the order A, C, D,
   E, B, F (F's palette last so the final look is painted once).
   After each: tests/build-check.sh and tests/smoke.sh green, new
   native unit tests wired into the build check, BUILDING.md updated
   when behavior changes, main pushed.
4. Final: full build check on a pristine clone, README and
   BUILDING.md brought current, docs/BUILD-OUT.md annotated with the
   landed state per area.

### Landed state (December 13, 2026, continuation swarm)

All six areas and the update-disconnect fix are integrated on
main, in the order: update fix, A, C (modules, then window
wiring), D (modules, then wiring), E (modules, then wiring), B
integration, F. Build check green after every integration and on
a pristine clone (ten steps: server native + smoke 29, server
cross-compile, session 25, image native, panels 31, perms 94,
settings 103, voice matcher 49, app cross-compile warning-clean).
Per area:

- **Update fix: landed.** Check is side-effect-free (fetch and
  compare only; a new "behind" outcome relabels the button);
  apply re-checks, disconnects only at pull time, builds into the
  app's own folder, relaunches, and auto-reconnects through the
  one-shot marker; a failed apply reconnects in place.
- **A (conversation): landed.** agent.c/session.c wired: send,
  streaming cards, Stop, session replay at startup, honest
  not-configured card. Oneshot default, session mode per config.
- **B (voice): landed.** voice.c/voice_match.c wired: mic button,
  Ctrl+Alt+Space, committed-plus-preview dictation, wake-word
  commands announced as cards before running.
- **C (images): landed.** Bitmap primitive in the draw layer;
  Attach button, Ctrl+V paste (file drop, PNG, DIB-to-BMP),
  thumbnail strip, card rendering with a bitmap cache, send-time
  store beside the session, carriage per config with the plain
  note card.
- **D (panels): landed.** Six rail views (Chat, Sessions, Files,
  Journal, Activity, Settings) on Ctrl+1..6, adopting this area's
  recommendation of the sixth entry; panels paint/click/key/wheel
  forwarded; New/Load session actions swap the live session with
  an agent-running guard.
- **E (permissions): landed.** Prompt cards with owned entries
  and the recorded-command caveats, allow-once via the companion
  transient file with result-arrival removal, confirmed editable
  allow-forever, deny, rail badge, poll timer, confirmed mode
  switch with the idle-reconnect rule, kill switch card. The
  server's permission model is untouched.
- **F (settings): landed.** Settings view, first-run checklist
  on Chat and in Settings, browser sign-in, palette adopted
  (rail refined to (19,25,34)). One reconciliation, recorded
  here: the shortcut table and MT_VIEW_* gained Sessions
  (Ctrl+1..6), so the table Settings renders and the keys the
  window obeys still cannot drift. tests/test_settings.c was
  written by the coordinator at integration (Crew F's bench test
  was never committed): 103 checks, 0 failures.

Windows runtime of everything above remains section 13's list;
nothing there is claimed by this annotation.

## 13. What awaits JD's workstation (expected, stated now)

Windows runtime of everything new; the MSVC build through build.bat;
a real agent conversation (a model CLI configured as agent_command);
Eagle Ear's model download and a live microphone; the 125/150 percent
DPI pass over the new views; the self-update cycle carrying this
build to the workstation. None of that is claimed by bench proof.

## 14. Phase 3 addendum: the chat span (December 13, 2026)

Phase 3 gave the conversation layer a second transport: beside
the local agent process, the chat can target the remote endpoint
on Elfie's bench over the tailnet, per the plan's sections 18
to 20. The design is docs/CHAT-SPAN.md (with its landed-state
annotation); the components are the workstation rendezvous
(server/chatd.c, built as tether-chatd), the app remote
transport (app/remote.c behind the agent.h window contract,
wired into app/main.c by the coordinator), the Settings Remote
section (transport, target, host, port, chatd command, and the
chat pairing token surface), and the bench bridge (bridge/),
which dials out to both workstation listeners and drives a
configured agent process whose tool calls pass the server's
gates with origin tailnet. The campaign's defect addendum (the
Chat view's clipped, unscrollable card stack) was fixed in the
same campaign: a shared scroll model across the panels, wheel
in the window and the focused edit control, a draggable
scrollbar, keyboard scrolling, and follow-the-tail only at the
bottom. Bench verification: build-check green including the
remote core's unit and loopback suites, the bridge smoke, and
the full-span smoke (tests/smoke-span.sh). The live session
checklist is docs/PHASE3-SESSION.md; what remains unproven
until it runs is listed there and in CHAT-SPAN section 8.
