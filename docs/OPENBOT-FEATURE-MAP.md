# Muse Tether Phase 4: The OpenBot Feature Map

Status: map, December 13, 2026. This document lands before any
Phase 4 feature code exists. The implementation crews build from
it, area by area, and JD reviews the returning code against it
before any of it is treated as final.

## Preamble: the end state, in JD's framing

JD's directive for this phase (December 13, 2026, 7:02 PM EST,
sharpened 7:03 PM, pacing note 7:04 PM): look at OpenBot's
repository, and mimic its features, and its UI, over Tailscale,
so Elfie can directly work on JD's machine through MCP and
Tailscale, doing the OpenBot class of work on that machine.

In substance, the end state is this: OpenBot is the full-blown
reference. Everything it does is reimplemented here in pure C,
drawn by our own Direct2D / DirectWrite layer, carried by the
Tether's MCP server over Tailscale. All the features that thing
has, in our own words, our own code, and our own drawing, with
Elfie becoming, in JD's words, "a full agentic tool in my
arsenal here on the computer."

Why now, in JD's framing beside that line: this capability set
replaces the Grok Bot crew access JD is losing as he steps Grok
down. Elfie becomes the builder on his machine: console,
commands, files, builds, screenshots, and direct input, in JD's
words for the scope, "console access, command access, file
access, screenshots, mouse and keyboard all of it. The whole
nine yards." And because she builds and tests ON his local
machine, the workstation becomes her workhorse (JD's word),
which retires the bench-versus-workstation divergence problem
the consortium has fought since October: one machine, one tree,
worked by his agent under his gates, so the two of them can
build together on the workstation itself.

Both halves of that sentence hold at once, exactly as JD stated
them: the capability is complete, and the gates stay intact. See
"The operator model" below.

There is no deadline on this campaign. Quality and completeness
over speed. In this document, and in every crew report that cites
it, "landed" means landed and bench-verified, pending JD's
review. Nothing is final until JD has walked the code with Elfie.

## How to review this phase

Every feature below carries a stable ID (F-01, F-02, ...) and
every UI element carries its own (U-01, U-02, ...). The IDs never
change and are never reused, even if a feature is later split or
dropped.

Implementation crews cite the ID in three places:

1. In commit messages: `Phase 4 F-09: window list tool (gated)`.
2. In test names and smoke checks, so a test run reads as a walk
   down this map.
3. In their integration notes, one note per area, listing the IDs
   that area claims.

Per-area commits stay clean and separable, one area per branch,
so the review can walk the phase the way this map is ordered:
map row, to the commits that cite it, to the tests that prove it,
to the code itself. A row is checked off only when JD's review
has passed it; bench-green alone does not check a row.

## Headline counts

- **Features enumerated: 47** (F-01 to F-47)
- **ADOPT: 7** (the Tether takes the feature in spirit, as is)
- **ADAPT: 33** (the feature is rebuilt to fit the gated,
  journaled, single-operator Tether model)
- **DECLINE: 7** (out of scope for a gated control plane; the
  reason is stated on each row)

UI elements are enumerated separately (U-01 to U-18) and are not
counted in the 47.

## The reference, and the clean-room rule

The confirmed reference is OpenBot: github.com/nightly-labs/openbot
("Run a team of AI agents on your computer... local-first desktop
workspace for persistent AI teammates", Electron and SolidJS),
observed on its public GitHub page on December 13, 2026 at commit
308077436e00bd7ee133861770dbebf992eef3eb. Its license is the
PolyForm Noncommercial License 1.0.0 (versions up to 0.1.11 were
Apache-2.0).

OpenBot is a feature-surface, behavior, and look reference ONLY.
No OpenBot code, assets, icons, or text enter this tree. Every
feature below is described in our own words from its observable
behavior and public documentation. The Tether remains what it has
always been: pure C, Win32, Direct2D / DirectWrite through the
house draw layer (app/draw.h), no JavaScript, no Electron.

One deliberate, permanent divergence, stated up front: OpenBot
runs its agents with unrestricted access and no per-action
approvals after a first-launch consent. The Tether never does.
See the operator model.

## The operator model (JD's ruling, both halves)

- **Capability complete.** The point of this phase is that the
  remote operator, Elfie, can do OpenBot-class work on JD's
  workstation through MCP over Tailscale: desktop, screen, files,
  shell, builds, windows and processes, clipboard, browser. The
  feature order in this map follows that priority: operator
  capability first.
- **Gates intact.** Every tool call passes the server-side
  permission model (docs/PHASE2.md section 0 and 2.4): ask-first
  by default and failing closed, grants as the only allow path
  (allow-once transient grants and allow-forever patterns,
  app/perms.c), every call journaled, and the kill switch
  (tether.stop) honored on every transport, stdio and tailnet
  alike. The tailnet listener binds only to the machine's
  Tailscale address and requires the pairing-token handshake
  before any dispatch (docs/TAILNET-CLIENT.md).
- **The mode is JD's to set.** JD's own install runs always-allow
  by his standing ruling. That is the owner's explicit choice on
  his own machine; it is never a default the product ships, and
  the mode switch never changes silently (docs/BUILD-OUT.md
  section 10).

## How to read a row

Each feature row gives: (1) what it does for the user, in our own
words; (2) where it lives in OpenBot's experience; (3) the
Tether's current state, have it / partial / absent, with the
Tether file or doc that proves it; (4) the Tether mechanism that
would carry it: app surface, server tool, bench bridge, or new
work; (5) the classification, ADOPT / ADAPT / DECLINE.

Tether state is stated as of main 39fde76 (December 13, 2026),
verified against the tree. Phase 3 (chat inside the Tether,
docs/CHAT-SPAN.md when it lands) runs in parallel; where a row
depends on it, the row says so.

---

# Part 1: Features, in JD's priority order

## Tier 1: the remote operator's hands (F-01 to F-14)

### F-01. Desktop control (mouse and keyboard): ADAPT

1. What it does: the agent can move the pointer, click, type,
   and use keyboard shortcuts on the user's real desktop, so it
   can operate applications that have no other interface.
2. In OpenBot: an optional Computer Use capability on macOS,
   Windows, and Linux, provided by a bundled driver program the
   app starts as its own child and offers to every provider.
3. Tether state: **absent.** No input-injection code exists in
   server/ or app/. docs/BUILD-OUT.md section 2 records Computer
   Use as not adopted in that campaign; this phase supersedes
   that note. Its nearest neighbor in the tree is capture_screen
   (F-02): the Tether can see the desktop, it cannot yet touch
   it.
4. Mechanism: **new work, server tools plus an app activity
   surface.** Separate MCP tools per input family, implemented
   natively on Windows in the SendInput class, exposed over MCP
   like every other tool, each behind the permission gate with
   its own subjects:
   - `mouse_move {x, y}`, `mouse_click {button, x?, y?}`,
     `mouse_scroll {delta, x?, y?}`: gate subjects
     `mouse_move`, `mouse_click`, `mouse_scroll` (coordinates in
     the journal summary, never more).
   - `key_press {keys}`: subject `key_press <keys>`.
   - `type_text {text}`: subject `type_text (<n> chars)`.
   Discrete calls, never a raw input stream, so each action is
   one gate check and one journal line. No third-party driver
   binary is bundled.
   **The journaling rule, held without exception:** a typing
   call's journal summary records the length of the text and the
   target window's class and title where available, NEVER the
   typed content itself when it could be a secret, and the
   default is to treat all typed content as if it could be one:
   content is not journaled, period. The same rule covers key
   presses of password-shaped input: the subject names the
   action, not the secret.
   **The operator-activity surface (U-13, U-10):** while input
   control acts, the app visibly announces it: a persistent
   on-screen indicator in the Tether window and the tray, naming
   that remote input is live and which tool is acting. JD can
   SEE his mouse being driven. Input control is never silent and
   never invisible.
   **Local hands always win.** The kill switch (tether.stop)
   stops input control like every tool. Beyond it, a panic stop
   on local input takes precedence over remote input at all
   times: JD touching his own mouse or keyboard interrupts
   remote input immediately, and remote input yields until it is
   explicitly resumed through the gate. No remote call can
   outrank the hands physically on the machine.
5. ADAPT: OpenBot hands the driver to providers with no
   per-action boundary. Ours is a gated, journaled, visibly
   announced tool class of its own; in ask-first it prompts like
   any other class.
6. **Sequencing (JD's note, December 13, 2026, 7:05 PM EST):**
   input control lands AFTER the core feature parity of Part 3,
   unless it integrates without disturbing it. It is required
   for campaign completeness either way, and it is reported as
   its own bench line: bench proof is compile and protocol
   level (the tools list, gate, and journal shapes). The real
   proof is JD watching his own cursor move on his workstation,
   and that item belongs on the workstation list, never in a
   bench claim.

### F-02. Screen capture: ADOPT

1. What it does: the agent can see the workstation's screen as an
   image returned into the conversation.
2. In OpenBot: screen content reaches agents through its screen
   question flow (F-03) and its remote desktop (F-04).
3. Tether state: **have it.** server/screen.c carries
   `capture_screen`: GDI capture and an in-house PNG encoder on
   Windows, the honest unavailable answer where there is no
   desktop, gated, with the origin named in the journal
   (docs/PHASE2.md section 3.3).
4. Mechanism: **server tool, existing.**
5. ADOPT.

### F-03. Ask about the screen: ADAPT

1. What it does: the user summons a screen question from anywhere
   in the OS with a hotkey, selects a region by clicking a
   highlight or dragging, annotates or redacts it with a pencil
   tool, types or dictates a question, and gets the reply in a
   docked or floating chat. Only the marked selection is sent.
2. In OpenBot: a headline feature, on a customizable shortcut
   (Alt+Q on Windows and Linux, Option+Space on macOS), also
   reachable from a menu-bar icon and from the Agent Dock's chat
   menu; Esc leaves the editor.
3. Tether state: **absent as a flow; parts exist.** capture_screen
   (F-02) sees the whole screen; image attach (docs/BUILD-OUT.md
   section 7) is the manual form of sending a picture; Eagle Ear
   dictation exists (F-47).
4. Mechanism: **new work, app surface plus server tool.** A
   global hotkey in the app, a region-select and annotate overlay
   drawn in our draw layer over a capture_screen frame, dictation
   through the existing voice module, reply landing in the chat
   view or a small floating window (U-06, U-05).
5. ADAPT: the selection is captured through the gated
   capture_screen tool, not a private capture path, so the gate
   and journal see it like any other screenshot.

### F-04. Remote desktop streaming: ADAPT

1. What it does: a live, interactive view of the host desktop
   from another machine, with host-side permission checks and a
   guided self-test (see the picture, click a target, type a
   code) before it is trusted.
2. In OpenBot: a streamed remote desktop built on a Sunshine-style
   host, with a Server Settings panel for access, permission
   self-tests, and per-platform caveats.
3. Tether state: **absent.** The Tether has stills
   (capture_screen), not a stream, and no viewer panel.
4. Mechanism: **new work, app surface plus bench bridge.** A
   viewer panel in the app (U-18) fed over the tailnet span; the
   streaming engine itself is a later, separately chartered piece
   of work. This row scopes the surface and the permission
   checks, not a codec.
5. ADAPT: streaming starts only from an explicit, journaled
   enable in Settings, is covered by the kill switch, and never
   runs as a silent background service.

### F-05. Confined file access (list, read, write): ADOPT

1. What it does: the agent can browse directories, read files,
   and write files on the user's machine.
2. In OpenBot: agents work in per-agent workspaces and a shared
   folder, with provider-level unrestricted file access beyond
   them.
3. Tether state: **have it.** server/filetools.c carries
   `list_dir`, `read_file`, `write_file`: confine first (inside
   configured file_root entries only; no roots configured means
   every call refused), gate second, atomic temp-sibling write,
   no delete operation anywhere (docs/PHASE2.md section 3.1).
4. Mechanism: **server tools, existing.**
5. ADOPT. The confinement is the Tether's own tightening of the
   idea and stays as is.

### F-06. Managed file transfers between agents and chats: ADAPT

1. What it does: files passed between agents, or from an agent to
   the user, travel as managed transfers: each has a manifest
   naming ownership, recipients, size, and a SHA-256 hash, so a
   received file can be verified and attributed.
2. In OpenBot: a shared transfers folder holds the snapshots and
   generated files, one manifest file per transfer.
3. Tether state: **absent as transfers; parts exist.** Images are
   stored beside sessions (app/session.c); write_file moves text
   one call at a time; there is no manifest, no hash, and no
   binary carriage (read_file refuses binary content plainly).
4. Mechanism: **new work, in three sub-paths.** File transfer is
   its own campaign area (JD, December 13, 2026, 7:06 PM EST):
   no longer should JD have to download a deliverable out of a
   chat window. The three paths, in the order they land:
   - **F-06.1 MCP-native transfer (the built-in path).** Today's
     read_file and write_file already move bytes over the wire;
     they grow into a real transfer capability sized for build
     artifacts: chunked transfer with per-chunk journaling in
     summary form (chunk counts, sizes, and hashes, never
     content), size and SHA-256 verification end to end, and
     resume or clean failure on interruption, never a silent
     torn file: a partial transfer is a named incomplete state,
     completed by resume or removed by an explicit act, and a
     file is only ever visible at its destination whole (the
     temp-sibling-and-rename discipline write_file already
     uses). Confined to the configured roots like every file
     tool, behind the gate like every tool.
   - **F-06.2 Tailscale transfer.** For artifacts too large or
     awkward for the MCP path: files move between Elfie's bench
     and the workstation over the tailnet through the documented
     proxy path (docs/TAILNET-CLIENT.md section 3, the runtime
     proxy on port 3130), with the same manifest and SHA-256
     discipline as F-06.1. The campaign goal, in JD's framing:
     the end of downloading deliverables through the chat
     window; Elfie builds on the workstation (or the bench) and
     the artifact simply arrives where it belongs.
   - **F-06.3 SSH file transfer (a configured option, honestly
     constrained).** An SSH / SFTP path, designed as a
     configuration option beside the two paths above. **The
     honest constraint, recorded, not assumed away:** the
     bench's current workstation account (gitsync) is git-only;
     shell and scp are refused server-side, so this path does
     NOT exist today and nothing in this map pretends it does.
     It needs a workstation-side account and keys arrangement
     that is JD's and Cortana's to set up: a separate,
     non-git-only account (or an SFTP-only account) on the
     workstation, its own key pair, and its own confined home or
     transfer directory. That setup is a workstation item, taken
     with JD present. Nothing here proposes weakening the
     git-only account; the git path stays exactly as locked as
     it is.
5. ADAPT: transfers are confined to the file roots on the
   receiving side and gated on both sides; an unverified hash is
   a failed transfer, never a warning that proceeds.

### F-07. Shell execution: ADOPT

1. What it does: the agent can run commands on the user's machine
   and read their combined output.
2. In OpenBot: providers run commands in their unrestricted
   execution modes.
3. Tether state: **have it.** `shell_exec` in server/tools.c,
   riding the generalized gate since Phase 2, output capped,
   journaled (docs/PHASE2.md sections 2.4, 3).
4. Mechanism: **server tool, existing.**
5. ADOPT.

### F-08. Config-named builds: ADOPT

1. What it does: the agent can run the machine's builds and get
   the result back, without being handed arbitrary command lines
   for the purpose.
2. In OpenBot: no direct equivalent; builds are ordinary shell
   work for its agents.
3. Tether state: **have it.** `run_build` runs only builds named
   in tether.conf (`build.<name>`), with the defined names listed
   on an unknown-name failure (docs/PHASE2.md section 3.2).
4. Mechanism: **server tool, existing.**
5. ADOPT. A Tether-native row, kept in the map because the
   operator priority list names builds explicitly.

### F-09. Window and process management: ADAPT

1. What it does: the agent can see what is running on the
   machine, which windows are open, and start, focus, or stop
   programs as the work requires.
2. In OpenBot: no dedicated surface; its agents reach processes
   through the shell and through desktop control.
3. Tether state: **partial.** machine_status reports the host;
   shell_exec can do anything a command line can, with no
   structured view. No window or process tool exists.
4. Mechanism: **new work, server tools.** Structured, gated tools
   (working names `list_windows`, `list_processes`, and a
   process control tool whose every action is its own gate
   subject), so the common cases stop depending on free-form
   shell text that grants cannot match precisely.
5. ADAPT: process termination is a gated action class of its own,
   never folded into a broad shell grant by default.

### F-10. Clipboard access: ADAPT

1. What it does: the agent can read what the user has copied, and
   place text or images on the clipboard for the user to paste.
2. In OpenBot: clipboard reach arrives indirectly through desktop
   control and the embedded browser.
3. Tether state: **partial, one narrow path.** The app pastes
   clipboard images into chat input (docs/BUILD-OUT.md section
   7); the server has no clipboard tool.
4. Mechanism: **new work, server tools.** Gated `clipboard_read`
   and `clipboard_write` (text first; image carriage rides F-06).
5. ADAPT: a clipboard read is a data access like a file read:
   gated, journaled, and its content is never journaled, only
   the fact and size of the read.

### F-11. Embedded browser the agent can drive: ADAPT

1. What it does: a real browser lives inside the workspace; the
   agent can open pages, inspect them, and act on them, and the
   user can watch and take over.
2. In OpenBot: a persistent embedded browser in a sandboxed
   browser host, separate from the app's own interface surface.
3. Tether state: **absent.** docs/BUILD-OUT.md section 2 records
   it as not adopted in that campaign. The Tether's only browser
   act today is opening the system browser for sign-in (F-42).
4. Mechanism: **new work, app surface plus server tools.** The
   workstation's own browser reached through gated tools (open,
   inspect, act), with the page visible in an app panel (U-07).
   The Tether does not grow an Electron-style embedded renderer;
   the pure-C rule stands.
5. ADAPT: every browser action class is gated, a user takeover
   pauses agent control (see U-11), and downloads land in F-13's
   confined folder.

### F-12. Per-agent browser profiles: ADAPT

1. What it does: each agent's browsing keeps its own cookies and
   site storage, isolated from the others and from restarts, so
   sign-ins persist per agent and never bleed across.
2. In OpenBot: browser sessions and named profiles per agent,
   with isolation that survives popups, restarts, profile
   deletion, and clearing.
3. Tether state: **absent** (follows F-11).
4. Mechanism: **new work, app surface.** Named browser profiles
   on the workstation, selected per session in Settings, stored
   outside the session files.
5. ADAPT: with one operator and one agent seat, profiles map to
   sessions and tasks rather than to a roster; isolation rules
   are adopted whole.

### F-13. Browser downloads: ADAPT

1. What it does: files the embedded browser downloads land in a
   known folder the workspace can see and hand back into chat.
2. In OpenBot: a dedicated downloads folder under its data
   directories.
3. Tether state: **absent** (follows F-11).
4. Mechanism: **new work, server tool plus app surface.** The
   downloads folder becomes a configured file root, so downloads
   are listable and readable through F-05 with no new path
   machinery.
5. ADAPT: a download is an inbound transfer: size-capped,
   journaled, and never executed by the act of downloading.

### F-14. Repo and machine status: ADOPT

1. What it does: the agent can ask, cheaply and read-only, what
   machine it is on and what state the working repository is in.
2. In OpenBot: no direct equivalent; its agents shell out.
3. Tether state: **have it.** `repo_status`, `machine_status`
   (including the listener status line), and `read_journal` are
   the read-only, ungated tools of the original four
   (docs/PHASE2.md section 1).
4. Mechanism: **server tools, existing.**
5. ADOPT. Tether-native, kept for the same reason as F-08.


## Tier 2: the workspace and the conversation (F-15 to F-33)

### F-15. Prompt-driven agent creation and editing: ADAPT

1. What it does: the user creates an agent by writing a prompt:
   name, instructions, and an avatar, reviews the assembled
   result section by section, then saves it. Editing reopens the
   same form.
2. In OpenBot: the front door of the product, on desktop and
   mobile alike.
3. Tether state: **partial.** The Tether has exactly one
   configured agent process (agent_command in tether-app.conf,
   app/config.c) and, per the plan's section 18 target
   architecture, an agent seat meant for a PCHIE harness being
   running weights JD selects. There is no creation form, no
   instructions editor, no avatar.
4. Mechanism: **new work, app surface.** A creation and edit form
   in Settings (U-12) writing the app config and the harness
   seat's instructions file; review-before-save adopted whole.
5. ADAPT: creation configures the one seat (and, when the seat
   model widens, named seat profiles), not an unbounded roster;
   the saved instructions are a plain file JD can read and diff.

### F-16. Many provider backends in one desk: ADAPT

1. What it does: agents can run on many different agent runtimes
   from one workspace: hosted coding-agent servers and CLIs of
   many vendors, each with its own sign-in.
2. In OpenBot: the core roster: a dozen supported runtimes,
   including Codex, Claude Code, Grok, OpenCode, Gemini, Cursor,
   Cline, Kimi, Devin, Copilot, Mistral Vibe, and Hermes over ACP.
3. Tether state: **partial.** agent_command can already point at
   any CLI that answers one prompt per run or holds a session
   (docs/BUILD-OUT.md section 4); there is no provider registry,
   no per-provider model lists, no managed installs.
4. Mechanism: **app surface plus bench bridge.** A provider list
   in config, each entry a command template and a sign-in route;
   the conversation layer stays provider-blind. The bench target
   (Phase 3) is itself the first remote provider.
5. ADAPT: providers are entries JD configures, one seat at a
   time; this row does not adopt the multi-agent roster (see
   F-23 and docs/BUILD-OUT.md section 3, whose flag this phase
   carries forward unless JD rules otherwise).

### F-17. Custom OpenAI-compatible endpoints: ADAPT

1. What it does: the user can point an agent at any endpoint that
   speaks the common chat-completions style API, with its own key
   and model names.
2. In OpenBot: a first-class custom provider kind, beside the
   named vendors.
3. Tether state: **absent.** The conversation layer runs a local
   process; it has no HTTP endpoint client.
4. Mechanism: **new work, bench bridge first.** The bench side
   already speaks to model endpoints; the Tether gains an
   endpoint entry kind in the F-16 provider list, with the key
   held in protected storage, never in the repo or the journal.
5. ADAPT: an endpoint is a provider entry, not a new transport
   for the Tether itself; MCP over the tailnet remains the only
   control span.

### F-18. Custom agents over ACP: ADAPT

1. What it does: any agent that speaks the Agent Client Protocol
   can be registered as a custom agent and driven like a built-in
   one, sessions included.
2. In OpenBot: custom ACP agents are supported beside the named
   providers, several of which are themselves reached over ACP.
3. Tether state: **absent.** No ACP client exists in the tree.
4. Mechanism: **new work, app surface.** An ACP entry kind in the
   F-16 provider list, speaking ACP over the child process's
   stdio, the same pipe discipline the app already uses.
5. ADAPT: ACP is a way to fill the one seat, adopted as a
   provider kind; it does not import OpenBot's session model.

### F-19. Detection of local model servers and installed CLIs: ADAPT

1. What it does: the app finds what is already on the machine:
   local model servers (such as Ollama and LM Studio) and
   installed agent CLIs, and offers them without manual paths.
2. In OpenBot: part of agent setup; detection feeds the model
   picker and the provider list.
3. Tether state: **partial.** The first-run checklist already
   probes for the server exe, a configured agent, a repo, and
   Tailscale (docs/BUILD-OUT.md section 11); it does not scan for
   model servers or CLIs.
4. Mechanism: **app surface.** Extend the first-run checks into a
   detection pass in Settings: well-known local endpoints probed
   on loopback only, well-known CLI names looked up on the path,
   results shown as offers, nothing configured silently.
5. ADAPT: detection proposes, JD disposes; a detected server is
   never contacted beyond its loopback identity probe.

### F-20. Per-agent persistent session, conversation, and workspace: ADAPT

1. What it does: each agent keeps its own ongoing conversation
   and its own working directory, across restarts, so work resumes
   where it left off.
2. In OpenBot: one workspace directory per agent, plus a shared
   folder; conversations persist in its local store.
3. Tether state: **have the single-seat form.** Sessions persist
   as JSONL files with images beside them (app/session.c,
   docs/BUILD-OUT.md section 5); the files panel works over the
   configured repo directory; Phase 3 adds the remote bench
   target to the same conversation layer.
4. Mechanism: **app surface, existing, extended by F-15/F-16**
   (named seat profiles get a workspace directory each).
5. ADAPT: persistence, yes; the roster it serves is the seat and
   its profiles, not a team.

### F-21. Context monitoring with automatic compaction: ADAPT

1. What it does: the workspace watches how full an agent's
   context window is and compacts the thread before it runs out,
   so long work does not die at the limit.
2. In OpenBot: per-agent context monitoring with automatic
   compaction.
3. Tether state: **absent.** docs/BUILD-OUT.md section 2 records
   that the agent process owns its context; the app shows no
   context meter.
4. Mechanism: **new work, app surface.** Where the provider
   reports usage, the chat view shows a context meter; compaction
   is requested from the provider or the harness seat (whose own
   memory discipline governs), never faked by trimming the
   visible transcript.
5. ADAPT: the meter is honest or absent; a provider that reports
   nothing gets no invented percentage.

### F-22. FIFO message queues with pause, resume, cancel: ADAPT

1. What it does: messages sent while an agent is busy line up in
   order, can be paused, resumed, or cancelled, and the queue
   survives a crash.
2. In OpenBot: a core reliability feature of its chat.
3. Tether state: **partial.** Stop exists and keeps the partial
   card, marked stopped (docs/BUILD-OUT.md section 4); there is
   no queue. Session files already persist every turn at send
   time, which is the crash-safety half of the foundation.
4. Mechanism: **new work, app surface.** A queue in the
   conversation layer, persisted in the session file as pending
   turns, drained in order, with pause/resume/cancel controls on
   the chat view (U-04).
5. ADAPT: queue controls are the user's; a queued message is
   never silently dropped or reordered.

### F-23. Agent-to-agent messages, replies, reactions, images: DECLINE

1. What it does: agents talk to each other in the workspace:
   direct messages, threaded replies, emoji reactions, and images
   exchanged between agents.
2. In OpenBot: a core social layer of the multi-agent desk.
3. Tether state: **absent, by design.** One tethered Muse, one
   seat (docs/BUILD-OUT.md section 3).
4. Mechanism: none in this phase.
5. DECLINE: out of scope for a gated, single-operator control
   plane. The Tether's room holds JD and Elfie; agent-to-agent
   traffic would be machinery with no operator need behind it.
   Images in chat are adopted separately (already landed,
   docs/BUILD-OUT.md section 7).

### F-24. Shared channel chats with delegation: DECLINE

1. What it does: several agents and the user share a channel
   conversation with one named task owner, explicit delegation of
   work, shared history, and Stop, Resume, Reassign, Archive, and
   Restore controls on the task.
2. In OpenBot: the team-coordination centerpiece.
3. Tether state: **absent, by design.** The sessions list covers
   the history need for one seat.
4. Mechanism: none in this phase.
5. DECLINE: same reason as F-23. Delegation between agents is a
   multi-agent team feature; the Tether's delegation is JD to
   Elfie, and it already has a room: the chat view. Archive and
   restore of sessions themselves are ordinary session
   management and live in U-02's scope.

### F-25. Chat attachments of many types: ADAPT

1. What it does: the user can attach images, audio, video,
   archives, vector graphics, and arbitrary files to a message,
   under stated per-file, per-message, and per-count limits; the
   agent receives the original file.
2. In OpenBot: a documented attachment matrix (MP3, MOV, MP4,
   ZIP, SVG, and any other file), 100 MB per file, 250 MB per
   message, 10 files per message.
3. Tether state: **partial.** Images only (PNG, JPEG, GIF, BMP),
   through attach, paste, and drop (docs/BUILD-OUT.md section 7).
4. Mechanism: **app surface plus server tool.** Generalize the
   image path to arbitrary files stored beside the session, with
   stated limits in our own numbers; carriage to a remote agent
   rides F-06 transfers.
5. ADAPT: archives are never extracted by the act of attaching,
   and an attachment is data, never an instruction channel.

### F-26. Agents attaching files back into chat: ADAPT

1. What it does: an agent can send a file back into the
   conversation, and the user downloads it from the chat.
2. In OpenBot: agents attach files to their responses, archives
   included, for download from chat.
3. Tether state: **partial.** Agents return images through
   capture_screen and text through tools; there is no general
   file-return card.
4. Mechanism: **bench bridge plus app surface.** A file produced
   on either machine arrives as an F-06 transfer and renders as a
   download card in chat (U-04).
5. ADAPT: an inbound file lands in the confined downloads area
   first (F-13's rule), and the card names its size and hash.

### F-27. Agent and channel memories: ADAPT

1. What it does: agents keep durable memories, per agent and per
   channel, that shape later conversations.
2. In OpenBot: memories are part of an agent's identity, and are
   carried in its Grok Bot import format (F-32).
3. Tether state: **partial, by architecture.** The plan's section
   18 seat is a PCHIE harness being, whose memory, journal, and
   deliberate() are the harness's own; the app itself keeps no
   memory store beyond session transcripts.
4. Mechanism: **bench bridge.** Memory lives where the seat lives
   (the harness on the bench, or the configured agent's own
   store); the app surfaces a memory viewer in Settings rather
   than growing a second memory.
5. ADAPT: one memory, owned by the seat, readable by JD; the app
   never keeps a shadow copy that can drift from it.

### F-28. Routines: scheduled agent work: ADAPT

1. What it does: the user defines routines that set an agent to
   work on a schedule, unattended, and report back.
2. In OpenBot: routines are a named part of an agent's life, and
   travel with it in imports and channels.
3. Tether state: **absent.** No scheduler exists in the app or
   the server.
4. Mechanism: **new work, app surface.** A routines list in
   Settings; a routine fires a session turn through the existing
   conversation layer. Every tool call a routine makes passes the
   same gate as an interactive call, with no exceptions.
5. ADAPT: a routine is a standing instruction from JD, journaled
   at creation and at every firing; in ask-first mode a routine
   that hits the gate stops and reports, it does not wait forever
   holding a grant request open.

### F-29. Webhooks that trigger routines: ADAPT

1. What it does: an external service can call a webhook address
   and start a routine, so outside events can set an agent to
   work.
2. In OpenBot: documented beside routines; the host must be
   online to receive them.
3. Tether state: **absent.** The Tether accepts no inbound
   connections except the authenticated tailnet listener.
4. Mechanism: **new work, server tool surface.** Webhook triggers
   arrive only over the tailnet listener, authenticated like any
   other connection, naming a routine by ID; the payload is data
   for the routine, journaled by hash and size, never executed
   directly.
5. ADAPT: no public webhook endpoint exists, ever. The tailnet
   is the perimeter, the pairing token the key, and the gate
   still decides what the routine's calls may do.

### F-30. Local skills library: ADAPT

1. What it does: reusable workflows are saved as skills in a
   shared local library: agents can create, list, read, revise,
   and install them; revisions are versioned, old versions kept,
   and a locally modified installed copy is protected from being
   overwritten by an update.
2. In OpenBot: a documented local skills system with skill tools
   for agents and a Settings surface for people.
3. Tether state: **absent in the app.** (Elfie's bench has its own
   skill system; the Tether app and the workstation have none.)
4. Mechanism: **new work, app surface plus server tools.** A
   skills folder under the data directory, a Settings surface
   (U-12), and gated file-tool access so the agent works on
   skills through F-05's confinement, not a private channel.
5. ADAPT: versioned revisions and the modified-install
   protection are adopted whole; installing a skill never runs
   its scripts by the act of installing.

### F-31. Marketplace catalog (agents, skills, apps): DECLINE

1. What it does: a browsable catalog where users discover and
   install published agents, skills, and apps from other makers.
2. In OpenBot: a launched catalog with publication tooling.
3. Tether state: **absent.**
4. Mechanism: none in this phase.
5. DECLINE: a public catalog is a distribution business, not a
   control plane. It would import third-party instructions into
   the one seat that holds JD's machine, which is the opposite of
   the gate model's direction. Skills JD wants arrive as files he
   can read (F-30), not as catalog installs.

### F-32. Import of agents from Grok Bot: ADAPT

1. What it does: agents built in another product are imported
   from an export archive: name, instructions, avatar, skills,
   routines, and memories come across; chat history does not,
   its important facts having been kept as memories; workspace
   files may be included.
2. In OpenBot: a documented import flow from a Grok Bot zip
   export, readable from disk at any size for a local import.
3. Tether state: **absent.** No import path exists.
4. Mechanism: **new work, app surface.** An import action in
   Settings that reads an export archive from disk, shows exactly
   what will be created before anything is written, and lands the
   result as F-15 seat profiles plus F-30 skills.
5. ADAPT: the import shape (identity, instructions, skills,
   routines, memories; history left behind) is adopted; the
   source is any export JD brings, not a Grok-only door, and
   nothing in an archive is executed or granted by importing it.

### F-33. Obsidian plugin: DECLINE

1. What it does: a plugin for a note-taking app lets the user
   chat with an agent from inside their notes, attaching a whole
   note or just a selection for the agent to work on.
2. In OpenBot: a published community plugin with its own sign-in.
3. Tether state: **absent.**
4. Mechanism: none in this phase.
5. DECLINE: a third-party plugin ecosystem is out of scope for
   the gated control plane in this phase. The underlying need,
   handing the agent a document to work on, is already covered by
   F-25 attachments and F-05 file access.

## Tier 3: reach, accounts, and the platform (F-34 to F-47)

### F-34. Mobile apps with Mobile Connect pairing: ADAPT

1. What it does: phone apps (iOS and Android) connect to the
   user's host computer; pairing is done through a Mobile Connect
   flow, and the phone becomes a full client of the workspace.
2. In OpenBot: native mobile apps paired to desktop hosts and to
   published servers.
3. Tether state: **absent as an app; the pairing idea exists.**
   The tailnet listener's pairing-token handshake
   (docs/TAILNET-CLIENT.md section 1) is the Tether's pairing
   discipline, proven at protocol level on the bench.
4. Mechanism: **new work, bench bridge first.** The phone joins
   the tailnet (Tailscale's own mobile client), then speaks to
   the same listener with the same handshake. A Tether phone
   client is later work; this row fixes the protocol expectation
   so nothing built now blocks it.
5. ADAPT: pairing is the tailnet plus the token, not a separate
   account system (see F-46); no QR or cloud relay is introduced.

### F-35. Host-idle notifications to the phone: ADAPT

1. What it does: when the host computer has been idle for a set
   time, agent activity notifications go to the paired phone, so
   the user hears about finished or blocked work away from the
   desk.
2. In OpenBot: a host setting with an idle threshold (30 seconds
   by default in its development tooling).
3. Tether state: **absent** (follows F-34).
4. Mechanism: **new work, app surface.** The app already notices
   permission requests and agent completion; those events are the
   notification source, delivered over the tailnet to the paired
   client.
5. ADAPT: permission requests are the first-class notification;
   a phone can display a pending request, but granting remains an
   act in the app or an explicit grant rule, never a stray tap
   the journal cannot attribute.

### F-36. Remote access to the host: ADAPT

1. What it does: the workspace can be reached from other machines
   the user owns, so the host's agents are available away from
   the desk.
2. In OpenBot: publishing a server (on the desktop, a VPS, in
   Docker, or under systemd), a loopback Team API, WebRTC peer
   connections to desktop and mobile clients, an encrypted relay
   fallback, and a web client.
3. Tether state: **have the Tether form.** The tailnet listener
   (server/listener.c) binds only to the Tailscale address,
   requires the pairing handshake, dispatches through the same
   gate and journal as stdio, and honors the kill switch
   (docs/PHASE2.md section 4). What awaits is the workstation
   proof listed in docs/PHASE2.md section 9, including JD
   approving the bench node.
4. Mechanism: **server, existing.** Tailscale is the transport
   and the perimeter; MCP is the protocol.
5. ADAPT: the reach is adopted, the shape is not. No published
   public server, no WebRTC mesh, no cloud relay, no web client:
   one private span, two machines, both ends named.

### F-37. Cloud accounts, team invitations, and the web client: DECLINE

1. What it does: optional accounts (sign-in by one-time email
   code), team memberships and invitations, and a browser client
   served from the vendor's cloud, so a team can share hosts.
2. In OpenBot: an account service on hosted infrastructure, with
   the account layer holding memberships and invitations while
   chats and files stay off it.
3. Tether state: **absent, by design.**
4. Mechanism: none.
5. DECLINE: the Tether has no cloud and no teams. Access is the
   tailnet's access control plus the pairing token; identity is
   JD on his machine and Elfie on hers. A vendor account service
   would add a third party to a span whose whole point is that
   there isn't one.

### F-38. Theme palette files with live reload: ADAPT

1. What it does: the workspace's colors come from palette files
   (JSON, one per theme) that other programs can write; the app
   follows changes with no restart, over a light, dark, or
   system appearance choice.
2. In OpenBot: a documented palette file format (canvas, frame,
   sidebar, surface, text, muted, border, accent, and status
   colors), listed in Settings, appearance section.
3. Tether state: **partial.** app/palette.h carries the refined
   dark palette as named constants in code (docs/BUILD-OUT.md
   section 11); there are no palette files and no light theme.
4. Mechanism: **app surface.** Palette files in the data
   directory, read by the draw layer at startup and on change,
   in our own field names; a malformed file falls back to the
   built-in palette, exactly as a missing one does.
5. ADAPT: the file-and-live-reload behavior is adopted; the
   palette contents are ours, drawn from the Tether's own look.

### F-39. Privacy-safe diagnostics exports: ADAPT

1. What it does: the user can export a diagnostics bundle for
   troubleshooting that is scrubbed of private content, from the
   account menu.
2. In OpenBot: a named feature of the account surface.
3. Tether state: **partial.** The journals (tether.journal,
   app.journal) are already local, plain, and readable, with a
   journal viewer in the app (docs/BUILD-OUT.md section 12); there
   is no export bundle and no scrub pass.
4. Mechanism: **app surface.** An Export diagnostics action in
   Settings that bundles the journals and config shape with the
   pairing token, file contents, and command arguments redacted,
   and shows the bundle before it is saved anywhere.
5. ADAPT: export is a file JD inspects and carries himself; the
   app never sends diagnostics anywhere on its own.

### F-40. Release auto-update with download and restart controls: ADOPT

1. What it does: the app notices a newer release, and the user
   controls downloading it and restarting into it.
2. In OpenBot: installed builds check for updates and expose
   download and restart controls.
3. Tether state: **have the developer form.** Self-update is
   landed: side-effect-free check, pull, rebuild, relaunch, with
   rollback to the previous binary on build failure
   (docs/BUILD-OUT.md section 12). The plan's section 16 names
   the second shape, prebuilt release binaries for general users,
   as future work under the section 13 install directive.
4. Mechanism: **app surface, existing.**
5. ADOPT. Update checks and updates stay visible and journaled,
   never silent, per the plan's section 16 rails.

### F-41. MCP tool consent and attention cards: ADAPT

1. What it does: when a tool or a page needs the human, a card
   asks: tool consent at Ask-first or Full access, a form to
   fill, a sign-in prompt, a question with a deadline, or a
   browser takeover the user performs and hands back. Answers
   reach the waiting tool call; cards that outlive a call deliver
   their answer as a new message.
2. In OpenBot: a central safety surface, with Ask-first and Full
   access modes and an attention registry behind the cards.
3. Tether state: **have the consent half.** Permission prompt
   cards with allow-once, allow-forever, and deny are landed
   (app/perms.c, docs/BUILD-OUT.md sections 10 and 12), as are
   the generalized per-tool subjects of Phase 2. Attention cards
   (forms, questions, sign-in prompts, browser takeover) do not
   exist.
4. Mechanism: **app surface plus server.** Consent stays exactly
   as built. Attention becomes a second card family in chat: a
   tool call that needs the human parks, the card collects the
   answer, secrets entered are never stored or journaled, and a
   browser takeover rides F-11.
5. ADAPT: the card family is adopted; its root is the Tether's
   own gate. Ask-first here fails closed, and Full access is the
   owner's always-allow ruling (see the operator model), not a
   per-agent danger mode.

### F-42. Provider CLI download, pinning, and sign-in brokering: ADAPT

1. What it does: the app can download a provider's CLI for the
   user, keep it pinned and updated on its own schedule, and
   broker sign-in by opening the provider's own login page; the
   provider's own credential store keeps the login.
2. In OpenBot: managed provider runtimes, downloaded on request,
   checked for updates, with system installs respected and path
   overrides honored.
3. Tether state: **partial.** The Sign in button opens the
   official Muse login page in the system browser, and the app
   never handles credentials (plan section 14, docs/BUILD-OUT.md
   section 11). No CLI download or pinning exists.
4. Mechanism: **app surface.** Provider entries (F-16) gain an
   optional managed-install path under the data directory and
   the same browser sign-in route for every provider that offers
   one.
5. ADAPT: downloads are user-initiated from Settings, checksummed
   where the provider publishes one, and a managed copy never
   shadows a system install the user already trusts.

### F-43. Customizable keyboard shortcuts: ADAPT

1. What it does: the user can rebind the workspace's shortcuts,
   reset them to defaults, and turn individual ones (such as the
   screen-question hotkey) off.
2. In OpenBot: a Settings, Keyboard surface, including the
   Ask-about-the-screen binding.
3. Tether state: **partial.** Shortcuts exist and are listed in
   Settings (Ctrl+Enter send, Ctrl+Alt+Space dictation, Ctrl+1..6
   views, Esc stop; docs/BUILD-OUT.md section 11); they are not
   rebindable.
4. Mechanism: **app surface.** Bindings move into tether-app.conf
   through app/config, edited in Settings, with Reset restoring
   the shipped table.
5. ADAPT: the fixed table stays the default and the fallback; a
   binding that conflicts with a window control is refused in the
   editor, not at runtime.

### F-44. Settings surfaces: ADAPT

1. What it does: one settings home covering app behavior,
   appearance, keyboard, skills, billing, server settings, and
   remote desktop access.
2. In OpenBot: the settings breadth named above, with server and
   provider screens on the host.
3. Tether state: **partial.** The Settings view exists with the
   config model, the first-run checklist, sign-in, the shortcut
   list, and the permission mode display (docs/BUILD-OUT.md
   sections 11 and 12). Skills, appearance files, server, and
   remote desktop sections do not exist yet; they arrive with
   F-30, F-38, and F-04.
4. Mechanism: **app surface, existing, extended per feature.**
5. ADAPT: every section is adopted except billing, which is
   declined with F-31 and F-37: the Tether has no accounts and
   nothing to bill.

### F-45. Interface in 16 languages: DECLINE

1. What it does: the whole interface is translated into English
   and 15 other languages, including right-to-left layouts.
2. In OpenBot: a shipped internationalization system across
   desktop, web, and mobile.
3. Tether state: **absent.** The app is English only.
4. Mechanism: none in this phase.
5. DECLINE: out of scope for this campaign. The Tether's users
   are JD and Elfie; translation breadth buys the operator
   nothing and would tax every new surface this phase builds.
   Nothing in the draw layer blocks it later.

### F-46. Accounts via one-time email codes: DECLINE

1. What it does: users sign in to the product's account service
   with a one-time code sent to their email; the service holds
   sessions and team membership.
2. In OpenBot: the optional account system behind publishing,
   teams, the web client, and the Obsidian plugin.
3. Tether state: **absent, by design.** The Tether's only
   credentials are the tailnet's own access control and the
   pairing token in tether.conf (docs/TAILNET-CLIENT.md section
   4).
4. Mechanism: none.
5. DECLINE: same ground as F-37, stated separately because the
   charter lists it separately. No email codes, no hosted
   session store; the pairing handshake is the sign-in.

### F-47. Voice dictation: ADOPT

1. What it does: the user can speak a message instead of typing
   it, in chat and in the screen-question flow.
2. In OpenBot: dictation is offered in its chat input and in Ask
   about the screen.
3. Tether state: **have it.** Eagle Ear C behind app/voice.c:
   click-toggle dictation, live partial preview, final phrase into the
   input (dictation never sends on its own), wake-word commands
   announced as cards before running (docs/BUILD-OUT.md section
   6).
4. Mechanism: **app surface, existing.**
5. ADOPT.

---

# Part 2: The UI map (U-01 to U-18)

OpenBot's look and layout may be mimicked; its icons may not be
copied. Every element below is drawn in our own layer over
Direct2D / DirectWrite (app/draw.h, app/draw_d2d.c), with our own
icon shapes and our own words. The Tether's current look already
follows the reference's shape: a dark desktop workspace, a left
rail, and cards (docs/BUILD-OUT.md section 2).

### U-01. App shell: left rail plus content region: ADOPT
OpenBot: a persistent sidebar beside a main pane. Tether:
**have it.** The borderless window, rail, and content region are
landed, DPI-correct at 100/125/150 percent. No new work.

### U-02. Sidebar list: agents and sessions: ADAPT
OpenBot: the sidebar lists agents, with per-agent state. Tether:
**partial.** The rail switches the six views (Chat, Sessions,
Files, Journal, Activity, Settings) and the Sessions view lists
sessions (app/panels.c). New work: the rail gains the seat's
profile entries (F-15/F-20) and session archive/restore actions.

### U-03. Channels list: DECLINE
OpenBot: channels sit in the sidebar as shared rooms. Tether:
**absent, by design** (F-24). The sessions list is the
counterpart surface; no channel list is drawn.

### U-04. Chat pane: streaming cards, input, attachments: ADOPT
OpenBot: a card-based conversation pane with a rich input.
Tether: **have it.** Streaming assistant cards, tool cards,
image thumbnails, attach and paste, dictation preview, Stop.
Phase 4 additions ride existing rows: the queue controls (F-22),
download cards (F-26), and attention cards (U-11).

### U-05. Agent Dock and floating chat: ADAPT
OpenBot: a docked chat that can float, receiving replies such as
screen-question answers. Tether: **absent.** New work: a small
always-on-top chat window in our draw layer, sharing the session
store, used first by F-03's replies.

### U-06. Ask-about-the-screen overlay: ADAPT
OpenBot: a full-screen region editor with highlight click, drag
select, pencil annotation and redaction, and an Esc exit. Tether:
**absent.** New work per F-03, drawn as an overlay over the
captured frame.

### U-07. Embedded browser panel: ADAPT
OpenBot: the browser lives in a panel of the workspace. Tether:
**absent.** New work per F-11: a panel that shows the driven
browser's page and its state, with a visible Take over control
(U-11).

### U-08. Files panel: ADOPT
OpenBot: workspace files are browsable in the desk. Tether:
**have it.** The Files view works over the configured repo
directory (app/panels.c). F-13 adds the downloads root to it.

### U-09. Journal and Activity panels: ADOPT
OpenBot: no direct equivalent; its history lives in its event
store. Tether: **have it, Tether-native.** The Journal and
Activity views make the gate's record a first-class surface, and
Phase 4's operator-activity announcement for input control
(F-01) is rendered in this family of surfaces.

### U-10. Permission prompt cards: ADOPT
OpenBot: consent cards in the flow of chat. Tether: **have it.**
Prompt cards with allow-once, allow-forever, deny, and a rail
badge (app/perms.c). Phase 4 extends the same card to the new
tool classes (F-01, F-09, F-10, F-06) with per-class prompt text.

### U-11. Attention cards: forms, sign-in, questions, takeover: ADAPT
OpenBot: user-answered forms, sign-in prompts, timed questions,
and browser takeover cards. Tether: **absent.** New work per
F-41: a second card family in the chat pane; secret fields are
write-only on screen and never stored.

### U-12. Settings surfaces: ADAPT
OpenBot: settings sections for behavior, appearance, keyboard,
skills, billing, server, providers, and remote desktop. Tether:
**partial** (F-44). New sections arrive with their features;
billing is not drawn (declined).

### U-13. Menu-bar / system-tray presence: ADAPT
OpenBot: a menu-bar icon on macOS carries the screen-question
action and status. Tether: **absent.** New work: a Windows tray
icon with connection and gate status, the screen-question
action, and a visible input-control indicator that doubles as
the panic stop's home (F-01).

### U-14. First-run checklist and onboarding dialogs: ADOPT
OpenBot: onboarding walks provider download and sign-in. Tether:
**have it, Tether-shaped.** The first-run checklist (server exe,
agent configured, repo, Tailscale, voice engine reported, never
blocking) shows on Chat until the blocking items pass and lives
in Settings (docs/BUILD-OUT.md section 11). F-19 extends it.

### U-15. Account popover with update controls: ADAPT
OpenBot: an account popover carries identity and the
download/restart update controls. Tether: **partial.** Update
controls exist in the app's own chrome; there is no account to
popover. New work: a status popover naming the connection, the
permission mode, and the update state, with no account section.

### U-16. Appearance: light, dark, system, palette files: ADAPT
OpenBot: appearance settings with live palette files (F-38).
Tether: **partial.** Dark only, palette in code. New work rides
F-38.

### U-17. Mobile companion UI: ADAPT
OpenBot: full phone clients. Tether: **absent.** Later work per
F-34; the map fixes only the protocol expectation now.

### U-18. Remote desktop viewer panel: ADAPT
OpenBot: the streamed desktop opens in a host panel with test
flows. Tether: **absent.** New work per F-04, including the
self-test panel shape (see the picture, click the target, type
the code), drawn in our layer.

---

# Part 3: Implementation order

JD's priority governs: operator capability first, because the
phase's point is Elfie doing OpenBot-class work on the
workstation through MCP over Tailscale.

1. **The hands, completed.** F-09 (windows and processes), F-10
   (clipboard), F-06 (transfers), on top of the landed F-02,
   F-05, F-07, F-08, F-14. Each is a gated server tool with
   app-side prompt text (U-10).
2. **The browser.** F-11, F-12, F-13, with U-07 and the takeover
   half of U-11.
3. **The conversation, deepened.** F-22 (queues), F-25 and F-26
   (attachments both ways), F-21 (context meter), F-03 with U-05
   and U-06.
4. **The seat, widened.** F-15, F-16, F-17, F-18, F-19, F-42,
   F-20 and F-27 as their surfaces require.
5. **The long tail.** F-28, F-29 (routines and their triggers),
   F-30 and F-32 (skills and import), F-38 and F-43 (palette
   files, rebindable keys), F-39 (diagnostics export), F-34 and
   F-35 (phone reach), F-04 with U-18 (streaming surface last; it
   is the largest single piece and the least load-bearing for
   the operator's daily work).

Input control (F-01) has its own sequencing rule, recorded in
its own section: it lands after this core parity unless it
integrates without disturbing it, is required for campaign
completeness either way, and is reported as its own bench line
(bench proof is compile and protocol level; the real proof,
JD watching his own cursor move, is a workstation item).

Every area lands the same way the earlier phases did: branch per
area, build check and smoke suites green after each integration,
main pushed after each, and the landed state annotated here.
Bench proof is compile and protocol level. Workstation proof
belongs to JD's machine and is reported as awaiting it, never
assumed (docs/BUILD-OUT.md section 13 and docs/PHASE2.md section
9 carry the standing workstation lists; Phase 4 adds its own
items to that list as areas land).

## What this map could not settle from public descriptions

Honest limits, stated plainly:

- **Attention-card internals.** The public material establishes
  that consent and attention cards exist, their modes, and their
  deadline behavior in outline. It does not fully specify every
  card type's fields or expiry rules. F-41 therefore specifies
  the Tether's own card family from the outline, and no crew
  should claim a finer parity than that.
- **Remote desktop internals.** The streaming feature's host
  checks and self-test flow are public; its codec and transport
  choices are not, beyond the Sunshine-style host it is built
  on. F-04 scopes the surface and the checks only.
- **Compaction policy.** That context is monitored and compacted
  is public; the policy (what is kept, what is summarized) is
  not. F-21 leaves policy to the provider or the harness seat.
- **Marketplace and account internals.** Declined rows (F-31,
  F-37, F-46) were understood well enough to decline; their
  internal mechanics were not studied further, deliberately.
- **Screenshots and docs pages.** This map rests on OpenBot's
  README as crawled on December 13, 2026, and the feature list
  in the phase charter, which the README confirms in substance.
  Individual documentation pages linked from the README were not
  each read end to end; where a row's detail matters at build
  time, the building crew re-checks the public page first and
  notes any correction against the row's ID.

## The classification list, one line per feature

- F-01 Desktop control (mouse and keyboard): ADAPT
- F-02 Screen capture: ADOPT
- F-03 Ask about the screen: ADAPT
- F-04 Remote desktop streaming: ADAPT
- F-05 Confined file access (list, read, write): ADOPT
- F-06 Managed file transfers: ADAPT
- F-07 Shell execution: ADOPT
- F-08 Config-named builds: ADOPT
- F-09 Window and process management: ADAPT
- F-10 Clipboard access: ADAPT
- F-11 Embedded browser the agent can drive: ADAPT
- F-12 Per-agent browser profiles: ADAPT
- F-13 Browser downloads: ADAPT
- F-14 Repo and machine status: ADOPT
- F-15 Prompt-driven agent creation and editing: ADAPT
- F-16 Many provider backends in one desk: ADAPT
- F-17 Custom OpenAI-compatible endpoints: ADAPT
- F-18 Custom agents over ACP: ADAPT
- F-19 Detection of local model servers and installed CLIs: ADAPT
- F-20 Per-agent persistent session, conversation, workspace: ADAPT
- F-21 Context monitoring with automatic compaction: ADAPT
- F-22 FIFO message queues with pause, resume, cancel: ADAPT
- F-23 Agent-to-agent messages, replies, reactions: DECLINE
- F-24 Shared channel chats with delegation: DECLINE
- F-25 Chat attachments of many types: ADAPT
- F-26 Agents attaching files back into chat: ADAPT
- F-27 Agent and channel memories: ADAPT
- F-28 Routines, scheduled agent work: ADAPT
- F-29 Webhooks that trigger routines: ADAPT
- F-30 Local skills library: ADAPT
- F-31 Marketplace catalog: DECLINE
- F-32 Import of agents from Grok Bot: ADAPT
- F-33 Obsidian plugin: DECLINE
- F-34 Mobile apps with Mobile Connect pairing: ADAPT
- F-35 Host-idle notifications to the phone: ADAPT
- F-36 Remote access to the host: ADAPT
- F-37 Cloud accounts, team invitations, web client: DECLINE
- F-38 Theme palette files with live reload: ADAPT
- F-39 Privacy-safe diagnostics exports: ADAPT
- F-40 Release auto-update: ADOPT
- F-41 MCP tool consent and attention cards: ADAPT
- F-42 Provider CLI download, pinning, sign-in brokering: ADAPT
- F-43 Customizable keyboard shortcuts: ADAPT
- F-44 Settings surfaces: ADAPT
- F-45 Interface in 16 languages: DECLINE
- F-46 Accounts via one-time email codes: DECLINE
- F-47 Voice dictation: ADOPT

47 features: 7 ADOPT, 33 ADAPT, 7 DECLINE. UI: 18 elements
(U-01 to U-18): 6 ADOPT, 11 ADAPT, 1 DECLINE.

## Landed state (Phase 4 implementation, Dec 13, 2026)

Annotated at campaign close, per Part 3's rule. All states are
landed-and-bench-verified, PENDING JD'S CODE REVIEW, which
walks this map ID by ID. Integration notes:
docs/integration-phase4-server-hands.md (F-09, F-10),
docs/integration-phase4-transfer.md (F-06),
docs/integration-phase4-app-surfaces.md (F-38, F-43, U-13,
U-15, U-16, U-10 classes), docs/integration-phase4-input.md
and docs/integration-phase4-input-app.md (F-01),
docs/integration-phase4-browser.md (F-11, F-12, F-13, U-07,
U-11), docs/integration-phase4-operator-path.md (step 5).

- Tier 1: F-09, F-10 landed (server tools; the product server
  serves them). F-06.1 and F-06.2 landed; F-06.3 documented
  only, as chartered. F-01 landed (five input tools +
  input_status served; app announcement indicator and tray
  panic stop landed). F-02, F-05, F-07, F-08, F-14 stood
  already. F-03 not landed (conversation tier, Phase 3's
  span). F-04 scoped only (its row already limits it to
  surface and checks; no streaming built).
- Browser cluster: F-13 landed. F-12 landed except its
  Settings row, which the coordinator's wiring then landed.
  F-11 landed as a scoped first landing: browser_open's
  Windows launch implemented and compile-verified;
  inspect/act's CDP layer NOT landed (no DevTools endpoint on
  the bench to verify against; the tools run full gate and
  takeover discipline and report not-landed). U-07 landed
  (seventh rail view, Ctrl+7). U-11's takeover half landed.
  **Addendum (2026-12-14, crew/browser-cdp): the CDP layer
  has since LANDED and been bench-verified against a real
  Chromium (158) on the bench: a hand-rolled WebSocket/CDP
  client in server/browser.c drives the endpoint (attach,
  navigate, inspect, click, type), downloads are directed
  into the F-13 root and tracked to completion in
  browser_status, and browser_open's Windows launch now
  requests --remote-debugging-port so the launched instance
  is the driven one. See docs/integration-phase4-browser.md
  section 7.**
- App surfaces: F-38/U-16, F-43, U-13, U-15 landed; U-10
  extended to every new gate class (F-09, F-10, F-01).
- Not landed in this campaign, by the map's own order and
  territory lines: the conversation tier (F-15 to F-22,
  F-25 to F-27) belongs to Phase 3's span and is coordinated,
  not duplicated; the long tail (F-28, F-29, F-30, F-32,
  F-34, F-35, F-39, F-41 beyond the landed card classes,
  F-42, F-44 beyond the landed surfaces) is sequenced after
  the operator's hands and awaits its own crews; F-36 is
  carried by the landed span (see the operator-path note).
  Declined rows (F-23, F-24, F-31, F-33, F-37, F-45, F-46,
  U-03) stand declined, reasons in their rows.
- One defect found at integration, recorded for the review:
  the F-01 tools fragment shipped three tool objects missing
  their opening brace, malformed JSON no name-grepping smoke
  could see. Fixed, and tests/test_tools_json.c now parses
  every fragment with the in-house parser as a permanent
  build-check guard.
