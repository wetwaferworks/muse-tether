# Phase 3 integration note: chatd (ChatD crew)

Branch: `phase3/chatd`. Files (this crew's pen, all new):
`server/chatd.c`, `server/chatd.h`, `server/chatd_main.c`,
`tests/test_chatd.c`, this note. Nothing else was edited;
`server/listener.c`, `server/dispatch.c`, `server/core.c`,
`server/tools.c`, and `app/*` are untouched, per the design
(docs/CHAT-SPAN.md section 9).

Implements docs/CHAT-SPAN.md sections 2, 3.2 to 3.5, 3.7
(workstation side), and 6 (chatd's part): the `tether-chatd`
rendezvous executable.

## What chatd does

- Spawned by the app over stdio pipes (Leg A). Dispatches
  nothing, has no tool surface, synthesizes no endpoint reply:
  in particular it never synthesizes `chat/done` (section 3.7).
  If Leg B drops mid-turn it reports `bridge: gone` via
  `chat/status` and the app closes the card with its own note.
- On the first Leg A frame (per the wire, `chat/config`), it
  applies the config (port, optional `remote_host`, optional
  rotated `chat_token`) and then starts the Leg B listener
  exactly once. Default port 8738.
- Leg B listener discipline is listener.c's, verbatim in
  effect: bind address found at runtime inside 100.64.0.0/10;
  0.0.0.0 and non-tailnet binds refused in code; one bridge at
  a time (further connects wait in the backlog); no listener
  without a chat token. A configured `remote_host` that is not
  the runtime-found tailnet address is a startup refusal with
  that plain detail in `chat/status`, never a rebind to it.
- Auth: the first Leg B line must be
  `{"v":1,"type":"chat/auth","id":...,"token":"..."}` (flat
  `token`, per section 3.3, not the MCP listener's params
  shape). Constant-time compare. Success returns
  `chat/auth_result` `ok:true`, injects `chat/status`
  (connected) to the app, and sends the bridge
  `chat/peer {"app":"present"}` when Leg A is attached.
  Failure, or any other first line: `chat/auth_result`
  `ok:false` with `"error":"auth refused"`, journaled without
  any token value, `chat/status` `bridge:"auth_refused"`
  injected, connection dropped. No frame relays in either
  direction before auth succeeds.
- Relay: known chat/1 turn frames (`chat/turn`, `chat/turn_ack`,
  `chat/chunk`, `chat/done`, `chat/activity`, `chat/tool_call`,
  `chat/tool_result`, `chat/stop`, `chat/error`) pass between
  the legs unchanged. `chat/status` is chatd-to-app only and is
  never relayed from either side; `chat/peer` and `chat/config`
  are never relayed. Unknown types get `chat/error`
  `unknown_type`; malformed frames get `bad_frame`; lines over
  1 MiB get `line_too_long`, are dropped, and the connection
  stays up (section 3.1).
- Status: `chat/status` is injected to the app on every Leg B
  state change (listening, auth ok, auth refused, hello,
  disconnect, kill-switch close) and in answer to the app's
  `chat/hello`. The bridge's `chat/hello` supplies
  `endpoint_id`, `driver_configured`, and `tools_leg` for the
  snapshot.
- Ping: `chat/ping` from either leg is answered `chat/pong`
  on the same leg, echoing the frame's `id` when present.
- Peer: `chat/peer {"app":"gone"}` is sent to a connected
  bridge when Leg A closes, before chatd exits.
- Kill switch: while `tether.stop` exists in the data
  directory, the accept loop refuses new Leg B connections and
  an active Leg B is closed at the next frame boundary (the
  serve loop polls every 200 ms and after every frame), with
  `chat/status` `bridge:"gone"` injected.
- Exit: when the app closes chatd's stdin, chatd stops the
  listener and exits 0.

## Data directory and token file expectations

- Data directory resolution is the server house one:
  `tether_config_load` (`MUSE_TETHER_HOME`, else
  `%LOCALAPPDATA%\MuseTether` on Windows, else
  `~/.muse-tether`). Journal is `<data dir>/tether.journal`
  (tool name `chatd`), kill switch is `<data dir>/tether.stop`,
  exactly the server's files.
- Chat token file: `<data dir>/chat-token.txt`, one line
  (section 4.2). Read only by chatd at startup. A `chat_token`
  delivered in `chat/config` is persisted there (0600 on POSIX)
  and becomes the expected token immediately; it is never
  journaled, and no status or error ever carries it. Journal
  lines record only the fact ("persisted from chat/config").
- Test hook: `MUSE_TETHER_CHATD_ADDR` (e.g. `127.0.0.1`)
  overrides the bind address; its use is journaled
  (`bind override`). A config value can never widen the bind:
  `chat/config` carries no bind address, only the optional
  `remote_host` consistency value described above.

## Build lines

Native (bench):

```
gcc -std=c17 -Wall -Wextra -O2 -o build/tether-chatd \
    server/chatd_main.c server/chatd.c server/core.c server/json.c -lpthread
gcc -std=c17 -Wall -Wextra -O2 -o build/test_chatd \
    tests/test_chatd.c server/chatd.c server/core.c server/json.c -lpthread
./build/test_chatd
```

Windows cross-compile (MinGW, win32-thread flavor on this
bench):

```
x86_64-w64-mingw32-gcc -std=c17 -Wall -Wextra -O2 \
    -o build/tether-chatd.exe \
    server/chatd_main.c server/chatd.c server/core.c server/json.c \
    -lws2_32 -liphlpapi
```

Both were run warning-clean by this crew (see the crew report).
For the coordinator's wiring into `tests/build-check.sh` and
the workstation `build.bat` / `CMakeLists.txt` (coordinator's
pen): add `tether-chatd` from `server/chatd_main.c` +
`server/chatd.c` + `server/core.c` + `server/json.c`, link
`ws2_32` and `iphlpapi` on Windows (the same pair listener.c
needs), `-lpthread` on POSIX, and run `test_chatd` beside the
other native suites. MSVC note: chatd.c uses the same
Winsock/GetAdaptersAddresses surface as listener.c, so whatever
the workstation build already does for the server applies.

## How the other crews run chatd in their harnesses

App crew (against a bench-hosted chatd, no tailnet):

```
MUSE_TETHER_HOME=<scratch dir> MUSE_TETHER_CHATD_ADDR=127.0.0.1 \
    ./build/tether-chatd
```

Then speak Leg A on its stdin/stdout: send
`{"v":1,"type":"chat/config","chat_port":<port>,"chat_token":"<throwaway>"}`
first (or pre-write `<scratch dir>/chat-token.txt`), then
`chat/hello` for a status snapshot. Until a bridge connects,
status reads `bridge:"waiting"`.

Bridge crew (Leg B against the same process): connect TCP to
127.0.0.1:<port>, send the `chat/auth` first line with the
throwaway token, expect `chat/auth_result` then `chat/peer`,
then `chat/hello`. The ChatD crew's own end-to-end loopback
smoke (config + hello, wrong-token refusal, good auth, hello
snapshot, turn relay app-to-bridge, chunk relay
bridge-to-app, ping/pong, kill-switch close, clean exit on
stdin close, journal checked for token absence) passed against
the native binary; the script was bench scratch, not committed,
because `tests/test_chatd.c` plus the bridge crew's
`tests/smoke-bridge.sh` are the durable coverage.

## Core API seam (tests/test_chatd.c uses it; harnesses may too)

The frame core in chatd.c is transport-free:
`chatd_handle_app_line`, `chatd_authenticate_bridge_line`,
`chatd_handle_bridge_line`, `chatd_bridge_disconnected`, and
`chatd_check_kill_switch` take emit callbacks, so unit tests
drive the whole protocol without sockets. `chatd_run` is the
stdio/socket runner chatd_main.c calls.

## Deviations and notes for the coordinator

- None in the wire design. One sequencing choice, stated
  plainly: the listener starts after the first Leg A frame is
  handled, not at process start, so a `chat/config` port/token
  governs the bind (the design sends config first; a first
  frame that is not config still starts the listener with the
  defaults and any token loaded from chat-token.txt).
- `chat/status` frames volunteered by a bridge are dropped
  with a journal line, not answered with an error: the design
  says only that they are never relayed.
