# Building and running Muse Tether

Muse Tether is pure C: no JavaScript, no Electron, no Python, and no
external libraries beyond the C standard library and OS APIs.

Two pieces:

- **tether-server**: the bridge. An MCP server (stdio transport in this
  build) that gives a Muse a tethered agentic interface on this
  machine: a permission-gated shell, repository status, machine
  status, and the journal, with every call logged.
- **muse-tether-app**: the chat window. Native Win32, drawn with
  Direct2D and DirectWrite through a thin house draw layer. Phase 1
  is the shell: the window opens and the input works, but the tether
  transport is not wired into the app yet (the server already answers
  over stdio).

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

A borderless window: drag by the title bar, resize by the edges, the
buttons at the top right minimize and close. Type in the box at the
bottom and press Enter. In Phase 1 messages stay in the window; the
shell tells you so itself.

## License

No license has been chosen yet. That decision belongs to the project
owner and will be recorded here when it is made.
