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
  the rail. There is no Muse conversation layer yet; the window
  says so itself rather than pretending.

Build notes for the Windows build: everything is pure C, including
under MSVC. The Windows SDK's `dwrite.h` only compiles as C++, so
the app declares the small slice of DirectWrite it uses by hand in
`app/dwrite_c.h` instead of including that header. The draw layer
pins its render target to 96 DPI, so the layout (which is computed
in window pixels) draws correctly at 100%, 125%, and 150% display
scaling alike.

## Build on Windows (the workstation)

From a Developer Command Prompt for VS, at the repository root:

```
build.bat
```

That produces `tether-server.exe` and `muse-tether-app.exe`.

Or with CMake (any generator):

```
cmake -S . -B build
cmake --build build --config Release
```

## Build the server on Linux

```
gcc -std=c17 -Wall -Wextra -O2 -o tether-server \
    server/main.c server/core.c server/tools.c server/json.c
tests/smoke.sh ./tether-server
```

The smoke test drives the server over stdio and checks the handshake,
the tool list, machine status, the permission model in both modes,
the journal, and the kill switch.

From the bench, `tests/build-check.sh` runs the whole verification
in one go: the native server build and smoke test, plus warning-clean
MinGW cross-compiles of both the server and the app for Windows.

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
| `tether.conf` | Configuration. `permission_mode=ask-first` (default) or `always-allow`. |
| `grants.txt` | Allow-forever patterns for the shell, one per line. A pattern matches a command exactly, or as a prefix when it ends in `*` (for example `git status*`). Lines starting with `#` are comments. Read fresh on every check: edit it while the server runs. |
| `permission-requests.log` | Pending permission requests recorded in ask-first mode when no grant matched. The command was refused; nothing ran. |
| `tether.journal` | The append-only journal: one line per call (UTC time, tool, arguments summary, result summary). Also readable through the `read_journal` tool. |
| `tether.stop` | The kill switch. Create this file and the server exits before handling the next request. Closing the server's stdin also ends it. |
| `tether-app.conf` | The app's configuration. Holds `repo_dir`: the checkout the Check for updates button works on (see Self-update below). Written on first use; edit it to point elsewhere. |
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

The read-only tools (`repo_status`, `machine_status`, `read_journal`)
are not gated. There is no delete operation in Muse Tether, by
design.

### The tailnet rule

This build has no network listener at all. When the network transport
lands, the server will bind the machine's Tailscale interface only:
the tether exists inside your own tailnet, never on a public
interface, with no port forwarding. A Muse account plus Tailscale
on both computers is the whole requirement list.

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

Typing an ordinary message and pressing Enter adds your card and an
honest status card: there is no Muse conversation layer yet, so
nothing is sent to a Muse. The window never invents a reply.

### Self-update (developer installs)

The **Check for updates** button serves installs built from a git
checkout (the developer shape). It works on the checkout recorded
as `repo_dir` in `tether-app.conf` in the data directory; on first
use that defaults to the folder the app executable lives in, which
is the checkout root when the app was built with `build.bat`.

On click, each step is reported in the window and journaled to
`app.journal`:

1. `git fetch`, then HEAD is compared with `origin/main`.
2. Up to date: it says so and stops. Behind: `git pull --ff-only`.
   A checkout that is not simply behind (local commits, diverged
   history) stops the update before anything changes.
3. The running executable is renamed aside (a running program
   cannot be overwritten, but it can be renamed), `build.bat`
   runs, and on success the new binary is started and this window
   exits. If `cl.exe` is not on PATH, it retries once through the
   Visual Studio 2022 Build Tools environment.
4. If the build fails, the previous executable is put back and
   this version keeps running, with the end of the build output
   shown. You are never left with nothing running.

The app must be disconnected to update (the rebuild also replaces
`tether-server.exe`), so Connect is dropped first, with a card
saying why. The previous binary, left as `muse-tether-app.old.exe`
after a successful update, is removed on the next start.

The planned shape for general releases is different: download a
prebuilt binary and swap it in, no checkout or compiler involved.
That is not implemented yet; the button above is the developer
shape only.

## License

No license has been chosen yet. That decision belongs to the project
owner and will be recorded here when it is made.
