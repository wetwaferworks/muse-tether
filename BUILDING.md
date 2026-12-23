# Building and running Muse Tether

Muse Tether is pure C: no JavaScript, no Electron, no Python, and no
external libraries beyond the C standard library and OS APIs.

Two pieces:

- **tether-server**: the bridge. An MCP server (stdio transport in this
  build) that gives a Muse a tethered agentic interface on this
  machine: a permission-gated shell, repository status, machine
  status, and the journal, with every call logged.
- **muse-tether-app**: the chat window. Native Win32, drawn with
  Direct2D and DirectWrite through a thin house draw layer. The
  window has real controls, the rail's Connect button starts the
  server and joins it over stdio, and the server's tools run from
  the rail. The conversation layer talks to one configured agent
  process (below); when none is configured the window says so
  itself rather than pretending.

Build notes for the Windows build: everything is pure C, including
under MSVC. The Windows SDK's `dwrite.h` only compiles as C++, so
the app declares the small slice of DirectWrite it uses by hand in
`app/dwrite_c.h` instead of including that header. The draw layer
pins its render target to 96 DPI, so the layout (which is computed
in window pixels) draws correctly at 100%, 125%, and 150% display
scaling alike.

## Build on Windows (the workstation)

CMake is the build; there is no other build system to keep in
step. You need two things installed:

1. **CMake** (https://cmake.org/download/, or
   `winget install -e --id Kitware.CMake`).
2. **A C compiler.** Either works; the build files prefer
   neither:
   - **MinGW-w64**, no Visual Studio needed, for example
     `winget install -e --id BrechtSanders.WinLibs.POSIX.UCRT`,
     which puts `gcc` and `mingw32-make` on PATH; or
   - the **Visual Studio** C compiler, used from a Developer
     Command Prompt for VS.

Then, at the repository root:

```
build.bat
```

build.bat is a thin driver over CMake: it picks the generator
that matches the compiler on PATH (MinGW Makefiles, or CMake's
default Visual Studio generator under a Developer Command
Prompt), configures into `build\`, builds, and copies
`tether-server.exe`, `tether-chatd.exe`, and
`muse-tether-app.exe` beside itself, which is the layout the
app expects (it starts the server from beside its own
executable, and the self-update looks for the rebuilt app in
the checkout root).

Or drive CMake yourself; the same build without the copy step.
The executables land together in the build directory's root,
whichever generator you use:

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

With MinGW that configure line names its generator:
`cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release`.
If a configure complains the generator does not match an
earlier configure, delete the `build` folder and run it again:
CMake caches the generator choice in it.

Cross-compiling for Windows from a Linux or macOS host with
MinGW-w64 works through the toolchain file in the repo (the
bench build check proves this path on every run):

```
cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-toolchain.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-win
```

## Build on Linux (the bench)

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
tests/smoke.sh ./build/tether-server
```

CMake puts every executable it builds in the build directory's
root: on Linux that is `tether-server`, `tether-chatd`, and
`tether-put` (the bench transfer client, Phase 4 F-06.2; it is
POSIX-sockets tooling and not a Windows deliverable). The smoke
test drives the server over stdio and checks the handshake,
the tool list, machine status, the permission model in both
modes, the journal, and the kill switch.

From the bench, `tests/build-check.sh` runs the whole
verification in one go: the native builds and smoke tests, the
unit suites, warning-clean MinGW cross-compiles of the server
and the app, and the CMake build itself, configured and built
natively and cross-compiled through the toolchain file.

## Running the server

The server speaks MCP over stdio: it reads JSON-RPC lines on stdin
and answers on stdout. Point any MCP client at the executable as a
stdio server, for example in the client's server configuration:

```json
{
  "muse-tether": {
    "command": "C:\\path\\to\\tether-server.exe",
    "args": []
  }
}
```

### Data directory

All owner state lives in one directory:

- Windows: `%LOCALAPPDATA%\MuseTether`
- Linux: `~/.muse-tether`
- Override with the environment variable `MUSE_TETHER_HOME`.

It is created on first run and holds:

| File | What it is |
| --- | --- |
| `tether.conf` | The server's configuration, its only source: the setup keys (`pairing_token`, `listen`, `listen_port`, `file_root`) and `permission_mode=ask-first` (default) or `always-allow`. Written by hand or by the app's Settings setup steps (see Setting up the server below). |
| `grants.txt` | Allow-forever patterns for the shell, one per line. A pattern matches a command exactly, or as a prefix when it ends in `*` (for example `git status*`). Lines starting with `#` are comments. Read fresh on every check: edit it while the server runs. |
| `carl-gate.txt` | The Carl allow-all gate's state file (see The Carl allow-all gate below). Written by the local gate action (`tether-server carl-gate open\|close`); read fresh on every permission check. Absent means closed. |
| `permission-requests.log` | Pending permission requests recorded in ask-first mode when no grant matched. The command was refused; nothing ran. |
| `tether.journal` | The append-only journal: one line per call (UTC time, tool, arguments summary, result summary). Also readable through the `read_journal` tool. |
| `tether.stop` | The kill switch. Create this file and the server exits before handling the next request. Closing the server's stdin also ends it. |
| `tether-app.conf` | The app's configuration. Holds `repo_dir`: the checkout the Check for updates button works on (see Self-update below). Written on first use; edit it to point elsewhere. Also holds `minimize_to_tray` (absent/off by default): set it to `on` and the app's minimize hides the window to the system tray instead of the taskbar; the tray icon's Open restores it where it was. |
| `app.journal` | The app's own append-only log: self-update attempts and outcomes, one line per step. |

### Permission modes

- **ask-first** (the public default): a `shell_exec` command runs only
  when a `grants.txt` pattern matches it. Otherwise the request is
  recorded in `permission-requests.log` and the call fails closed.
  Nothing is ever silently allowed.
- **always-allow**: every command runs. This is the owner's explicit
  trust choice, set in `tether.conf`
  (`permission_mode=always-allow`) or per-run with the environment
  variable `MUSE_TETHER_PERMISSION_MODE=always-allow`.

The read-only tools (`repo_status`, `machine_status`, `read_journal`,
`gate_status`) are not gated. There is no delete operation in Muse
Tether, by design.

### The Carl allow-all gate

Added 2026-12-23 on JD's commission: an allow-all gate scoped to
Carl research on the owner's own hardware, so a paired Muse can
run the Carl campaign (shell commands, background jobs, file
queries) without a per-call approval knock for every command.

- **State** is the file `carl-gate.txt` in the data directory,
  read fresh on every permission check (the `grants.txt`
  discipline), so closing the gate takes effect on the very next
  call, mid-session. Absent, unreadable, or a first meaningful
  line other than exactly `open` means **closed** (fail closed).
- **Opening and closing are local actions only.** From a shell on
  the machine itself: `tether-server carl-gate open`,
  `tether-server carl-gate close`, `tether-server carl-gate
  status`. No tool call can open the gate; the client side alone
  can never raise it. The owner can close it at any moment (the
  command above, or editing the file), and the `tether.stop`
  kill switch overrides the gate as it overrides everything.
- **Scope.** With no further lines, an open gate covers every
  gated subject (allow-all proper). `pattern=<grant pattern>`
  lines after the `open` line (same matcher as `grants.txt`)
  scope the gate to matching subjects only. Patterns survive an
  open/close cycle. File confinement is **not** the gate's to
  waive: the file tools stay inside the `file_root` entries in
  `tether.conf` whether the gate is open or not.
- **Journaling is unchanged.** Opening and closing are journaled,
  and every call the gate allows gets its own journal line (tool
  `carl-gate`, the subject, the fact of the gate allow) in
  addition to the dispatcher's per-call line. Allow-all changes
  approval, never record-keeping.
- The `gate_status` tool reports the posture at any time:
  permission mode, gate state, pattern count, file-root count.
- When the gate is closed, ask-first (or `always-allow`, if the
  owner set it) governs exactly as before. The gate does not
  weaken grants, the kill switch, or pairing in any state.

### The tailnet rule

The server's listener binds the machine's Tailscale interface only
(an address in 100.64.0.0/10, found at runtime): the tether exists
inside your own tailnet, never on a public interface, with no port
forwarding, and every connection must present the pairing token.
The listener is off until you turn it on (Settings setup steps,
or `listen=on` in `tether.conf`). A Muse account plus Tailscale
on both computers is the whole requirement list.

## Setting up the server

Everything the server needs is set inside the app. Launch
`muse-tether-app.exe`, open **Settings**, and work through
the five steps at the top of the page, under **Set up Muse
Tether**. Each step says plainly what state it is in; the
last line of the steps says **You are ready** when everything
is in place, and names what is still to do until then. The
raw settings live below the steps, under **Advanced**; you
do not need them for setup.

1. **Server.** A status line: whether the Tether server is
   running and connected to the app. **Connect** in the left
   rail starts it.
2. **Pairing token.** The step shows whether a token is set,
   never its value. Press **Generate token** to mint one: 128
   bits from the operating system's CSPRNG, written by the app
   into `tether.conf` in the data directory, and shown exactly
   once, so copy it then. A client connecting over the tailnet
   must present this token. If a token is already set,
   including one placed by hand, the button reads
   **Regenerate token** and the first press only shows the
   warning: a new token replaces the old one in `tether.conf`
   and invalidates it for every client. A second press,
   **Confirm regenerate**, is the act that mints. **Replace
   token** instead writes a token you paste into its field
   (for example one generated on another machine).
3. **File folder.** Press **Add folder...** and pick each
   folder the server's file tools may touch (up to 8); select
   a row and **Remove selected** to drop one. With no roots,
   the file tools refuse every call.
4. **Listener.** Toggle **Listener: on** and set the port
   (default 8737), then press **Apply server setup**. Apply
   writes `listen`, `listen_port`, and the `file_root` lines
   to `tether.conf` (the token buttons write at once; they
   are not part of Apply). The server reads `tether.conf`
   when it starts, so the configuration applies on the next
   **Connect**; when a local tether is connected and idle,
   the app reconnects it at once so the server restarts on
   the new configuration. The STATUS panel then reads
   `listener: listening` with the machine's tailnet address.
5. **Permission mode.** A status line explaining the current
   mode in one sentence: **ask-first** (every tool call asks
   before it runs, unless that exact call was allowed
   forever) or **always-allow**. The mode is switched in the
   left rail, never from setup; it stays **ask-first** unless
   you switch it (see Permissions below).

No step above needs a text editor or a hand-edited file.

### The manual path (advanced)

`tether.conf` in the data directory remains the server's only
configuration source, and a hand-edited file stays
authoritative: the app surface is a writer of that file, not
a replacement store, and it preserves the keys and comments
it does not own. The keys (see also docs/PHASE2.md, section
2.3):

| Key | Meaning |
| --- | --- |
| `permission_mode` | `ask-first` (default) or `always-allow`. |
| `pairing_token` | The shared secret a tailnet client must present. The listener will not start without one. |
| `listen` | `on` or `off` (default `off`): start the tailnet listener. |
| `listen_port` | The listener's port (default 8737). |
| `file_root` | A folder the file tools may touch; repeat the line for up to 8. |
| `browser_downloads_root`, `browser_exe`, `browser_profile.<name>`, `build.<name>` | The browser and build tool configuration (Phase 4). |

Changes to the file apply when the server next starts.

## Running the app

```
muse-tether-app.exe
```

A borderless window with real controls:

- The three buttons at the top right **minimize**, **maximize /
  restore**, and **close** the window. They are always visible and
  highlight under the mouse (close highlights red). Drag by the
  title bar to move, drag the edges to resize, double-click the
  title bar to maximize or restore.
- Minimize is the ordinary taskbar minimize; with
  `minimize_to_tray=on` in `tether-app.conf` it hides the window
  to the system tray instead, and the tray icon (click, or **Open
  Muse Tether** on its menu) restores the window where it was.
  The app's icon everywhere (taskbar, tray) is the one asset
  `app/app.ico`, compiled in through `app/app.rc`: replace that
  file and rebuild to change it.

### Connect

The **Connect** button in the left rail starts `tether-server.exe`
(it must sit beside `muse-tether-app.exe`; `build.bat` builds them
side by side) as a child process and performs the MCP handshake
over stdio. The STATUS block then shows the connection, the
server's name and version, and the server's tools appear under
TOOLS in the rail. **Disconnect** stops the server. If anything
goes wrong (the server file is missing, it does not answer), the
status block and a message card say what happened in plain words.

### Running tools

Click a tool in the rail to run it; its result lands as a message
card.

- `machine_status` and `read_journal` run at once.
- `repo_status` runs against the folder the app was started from.
- `shell_exec` needs a command: clicking it arms the input box.
  Type the command, press Enter, and it runs under the server's
  permission model, unchanged. In ask-first mode the server records
  the request in `permission-requests.log` and refuses it unless a
  grant matches; the refusal is shown as a card. The app never
  silently allows a command. Escape in the box cancels.

Typing an ordinary message and pressing Enter sends it to the one
configured agent process (the `agent_command` / `agent_args` keys in
`tether-app.conf`; any command-line program that answers a prompt,
for example a model CLI in print mode). In the default `oneshot`
mode each message runs the command once: the message goes to its
stdin (and as the final argument when `agent_args` contains
`{prompt}`), its stdout streams into the reply card, its stderr
shows as dim activity lines, and a non-zero exit is reported
honestly. `agent_mode=session` keeps one long-lived process
instead, ending each turn at the `agent_turn_marker` line or after
`agent_idle_ms` of quiet. The Stop button (or Escape) ends the
in-flight turn and keeps the partial reply. When no agent is
configured, the window posts an honest status card naming the
remedy; it never invents a reply. Every turn is saved in the
session store (`sessions/` in the data directory, one `.jsonl`
file per session), and the active session's history replays when
the window opens.

### Images

The **Attach** button left of the input box attaches an image
(PNG, JPEG, GIF, or BMP) to the next message; so does pasting an
image with Ctrl+V (a copied file, PNG clipboard data, or a bitmap).
Pending attachments show as thumbnails above the input; click one
to remove it. On send, attachments are copied beside the session
file and the user card shows the first one. How the agent receives
them depends on the configuration: if `agent_args` contains
`{images}`, one `--image <path>` per image is substituted there;
otherwise the stored paths are listed at the end of the stdin
message. A card after the message states which happened, in plain
words; when no agent is configured, the card says the agent was
not given the images. Animated GIFs show their first frame.

### Views

The rail's view switcher (Ctrl+1..6) changes the main area:
**Chat**, **Sessions** (the saved conversations, newest first;
click one to load it, or start a new one), **Files** (a read-only
tree and viewer over `repo_dir`; nothing there edits, moves, or
deletes), **Journal** (the tether and app journals merged, newest
last), **Activity** (tool calls from the journal, refusals marked),
and **Settings**. Panel views take the keyboard (arrows, Page
Up/Down, Home/End, Enter, F5) and the mouse wheel.

### Permissions

When the server records a refused command in ask-first mode, a
permission card appears in Chat (a badge in the rail counts the
waiting ones). The card shows the command **as recorded**: the
server collapses it to one line and caps it at 511 characters, so
it may not be the exact original, and the card says so. Three
buttons:

- **Allow once**, for a shell command the app itself sent,
  writes a temporary grant, re-issues the command, and removes
  the grant the moment the call's result arrives (a leftover
  is swept at the next app start). For any other call, above
  all one that arrived over the tailnet, the app cannot
  re-issue it: the button writes the temporary grant and the
  card (and a Tether message) say so plainly. Nothing is
  re-run; the grant covers the caller's next try of the same
  call, and that try will be allowed. The one-time grant is
  cleared when the app restarts, so a retry after a restart
  asks again with a new card. Nothing anywhere re-runs a
  refused call on its own: a grant only ever takes effect on
  the next try.
- **Allow forever** writes the grant to `grants.txt`
  permanently, in the act of clicking, for the command exactly
  as the card shows it. For a shell command the app itself
  sent, the call is then re-issued at once under the new
  grant, like Allow once (or the card says why it was not, and
  that running it again is covered); for the other tool
  classes and tailnet calls nothing is re-run, and the card
  (and a Tether message) say the caller's next try of the
  same call will be allowed under the grant. A wider pattern (end it with `*` for a prefix) is
  still possible: edit the pattern line in `grants.txt` and
  the gate reads it the same way.
- **Deny** writes nothing.

The rail also shows the current `permission_mode`, a **Switch
permission mode** button (the switch is confirmed in Chat first,
written to `tether.conf`, journaled, and takes effect on the next
Connect; a connected, idle tether is reconnected so it applies at
once), and a **Kill switch** button that creates `tether.stop`:
the server exits before its next request. Clearing it is manual
on purpose; delete the file by hand.

### Settings and first run

The Settings view opens with the **Set up Muse Tether**
steps (see Setting up the server above): the setup wizard is
the top of the page. Below it, under **Advanced**, the raw
fields edit `repo_dir`, `agent_command`, `agent_args`,
`agent_mode`, and the voice wake word (Tab moves between
fields, Enter saves); they are functionally unchanged by the
face pass. Its permission row routes to the Chat permission
cards; the mode itself is only ever written through the
confirmed rail switch above. The **Sign in** button
opens the official Muse login in your browser: sign-in happens
there, the app never sees or stores a password, and nothing
returns to the app yet.

On first run, a checklist card sits at the top of Chat until the
blocking items pass: the server executable beside the app, an
agent configured, a valid `repo_dir`, and Tailscale present. The
Eagle Ear check (DLL and model) is reported but never blocks.
The same checklist lives permanently in Settings.

### Voice

The **Mic** button at the left of the input box (the Stop button
keeps the right while an agent turn runs) toggles dictation, as
does **Ctrl+Alt+Space** while the window is focused. It is a
click toggle, not push-to-talk: one click starts listening, the
next click stops, and nothing needs to be held down. Speech comes
from the Eagle Ear engine (`eagle_ear.dll`, loaded at runtime;
model and wake word are the `voice_dll`, `voice_model`, and
`voice_wake` keys in `tether-app.conf`). The button reads
**Listening...** while dictation runs and **Voice off** when voice
is unavailable; a status card says why in plain words, naming the
stage that failed (the DLL was not found, would not load, or is
an incomplete build; which model folder was checked and which
file it lacks; or the microphone's own error) and nothing is ever
downloaded. Dictated
text lands in the input box as a live preview over your existing
text and is committed when the phrase finishes; dictation never
sends on its own. Phrases beginning with the wake word (default
"tether") are commands instead: "tether connect", "tether
disconnect", "tether run <tool>", "tether check for updates",
"tether send", and "tether stop". The window announces each
command as a card before running it. For "tether run shell exec"
the command is the current input-box text.

Placing the DLL and the model (neither is in this repository;
the app downloads nothing):

- Put `eagle_ear.dll` beside the app executable (or name its
  path with the `voice_dll` key). The DLL comes from an
  eagleear-c build (`bin\eagle_ear.dll`); it imports only
  Windows system DLLs, so nothing else travels with it.
- The model is NVIDIA's Parakeet TDT 0.6B v2 (CC-BY-4.0),
  converted to a folder holding `model_weights.safetensors`
  (any `*.safetensors` is accepted) and a SentencePiece file
  whose name ends in `tokenizer.model`. Put that folder at
  `models\parakeet-tdt-0.6b-v2` beside the app; the app checks
  there directly, whatever the working directory is. The other
  accepted locations, in the engine's own order after a
  `voice_model` setting: the `EAGLE_EAR_MODEL` or
  `PARAKEET_MODEL` environment variable, the folder named by
  the first line of `eagle-ear-model.txt` beside the app, then
  `models\parakeet-tdt-0.6b-v2` under the working directory.

### Self-update (developer installs)

The **Check for updates** button serves installs built from a git
checkout (the developer shape). It works on the checkout recorded
as `repo_dir` in `tether-app.conf` in the data directory; on first
use that defaults to the folder the app executable lives in, which
is the checkout root when the app was built with `build.bat`.

Checking and applying are separate clicks, and each step is
reported in the window and journaled to `app.journal`:

1. **Check for updates** only fetches and compares HEAD with
   `origin/main`. It changes nothing and never disconnects the
   tether server: up to date says so and stops, with the
   connection untouched.
2. When a check finds the checkout behind, the button becomes
   **Update now**. Clicking it re-checks first (a checkout fixed
   by hand in the meantime stops the apply before anything
   changes), then, only at the moment of the pull, drops the
   connection: the rebuild also replaces `tether-server.exe`,
   which cannot be overwritten while it is running. A card says
   why, at that moment and not before.
3. `git pull --ff-only`. A checkout that is not simply behind
   (local commits, diverged history) stops the update before
   anything changes, in both phases.
4. The running executable is renamed aside (a running program
   cannot be overwritten, but it can be renamed), `build.bat`
   runs (it drives CMake; see the build section above) with its
   output landing in the folder the app runs from, and on
   success the new binary is started and this window exits. If
   the build does not finish, it retries once through the
   Visual Studio 2022 Build Tools environment, which gives the
   retry the Visual Studio generator and `cl.exe` on PATH.
5. If the build fails, the previous executable is put back and
   this version keeps running, with the end of the build output
   shown, and the window reconnects in place. You are never left
   with nothing running.

When the update did disconnect a live connection, the new
instance reconnects on its own at startup (a one-shot marker in
`tether-app.conf` tells it to; the marker is consumed once). The
previous binary, left as `muse-tether-app.old.exe` after a
successful update, is removed on the next start.

The planned shape for general releases is different: download a
prebuilt binary and swap it in, no checkout or compiler involved.
That is not implemented yet; the button above is the developer
shape only.

## Phase 3: chat over the tailnet (the chat span)

The design is `docs/CHAT-SPAN.md`; the first live session is
run from `docs/PHASE3-SESSION.md`. Three pieces:

- `tether-chatd.exe` (built by `build.bat` and CMake beside the
  server and the app) is the workstation rendezvous. The app
  spawns it over stdio; it binds only the workstation's
  Tailscale address (default port 8738) and relays the chat
  protocol between the app and the bench endpoint. It reads
  the chat pairing token from `chat-token.txt` in the data
  directory; the app itself never holds the token's value.
- The app's conversation layer gains a remote transport
  (Settings, Remote section): transport Local agent or Remote
  endpoint, the endpoint's name, this machine's tailnet
  address, the chat port, and the token surface (Generate shows
  the new token once; Replace takes a pasted one). Local mode
  is unchanged in behavior. With Remote selected, sends,
  streaming, Stop, tool-activity cards, and tool-result images
  travel the wire; the eight statuses in the design are the
  only things an unreached endpoint can produce.
- `bridge/` is the bench-side endpoint (pure C; build with
  `bridge/build.sh`). It dials OUT to chatd and to the
  workstation's Phase 2 listener (the bench accepts no inbound
  connections), authenticates to both with their pairing
  tokens, and drives a configured agent process (plain, btp
  tool-protocol, or MCP classes) whose tool calls pass the
  workstation server's permission gates with origin `tailnet`.
  Its config is `bridge.conf` in `$MUSE_TETHER_BRIDGE_HOME`
  (keys in `bridge/bridge.h` and the bridge README section of
  `docs/CHAT-SPAN.md` section 6); the chat token in it is a
  secret and never enters the repository or any log.

Verification from the bench: `tests/build-check.sh` runs the
whole suite, including the remote core's unit test and six
loopback scenarios against the real chatd, the bridge smoke
(51 checks), and `tests/smoke-span.sh`, which runs one full
turn through the real chatd, the real bridge, the scripted
driver double, and a bench-local server in a single run.

## License

No license has been chosen yet. That decision belongs to the project
owner and will be recorded here when it is made.
