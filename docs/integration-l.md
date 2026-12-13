# Integration note — Area L (tailnet listener), Phase 2

Crew L, branch `phase2/l`, base main 5d0ba1a. Files delivered:
`server/listener.c` (replaces the foundation stub),
`tests/smoke-listener.sh`, this note. `server/listener.h` is
unchanged: the landed API was sufficient, no change requested.

## What landed

- `tether_listener_start/stop/status` per listener.h. One thread,
  one client at a time; further connects wait in the listen
  backlog (8). The listener lives alongside the stdio loop in
  server/main.c exactly as the foundation wired it; no main.c
  change is needed from the coordinator for Area L.
- Bind address: at runtime, the first interface IPv4 address in
  100.64.0.0/10 wins (getifaddrs on POSIX, GetAdaptersAddresses
  on Windows). No such address means no listener, journaled.
  The selected address is re-checked against the tailnet range
  in code before binding; 0.0.0.0 is refused in every path,
  including the env hook (an unparseable or 0.0.0.0 override is a
  journaled refusal).
- Test hook: `MUSE_TETHER_LISTEN_ADDR` (dotted quad) overrides
  the bind address; its use is journaled as
  `listener / bind override / MUSE_TETHER_LISTEN_ADDR override in use: <addr>`.
  A config file alone can never widen the bind (there is no conf
  key for the address; listen_port only sets the port).
- Refusals, all journaled, all returning 0 so stdio never stops:
  listen=on with an empty pairing_token; listen_port out of
  range; no Tailscale address; socket/bind/listen/thread
  failures. listen=off (the default) returns 0 silently: off is
  the normal state, not a refusal.
- Framing: newline-delimited JSON-RPC identical to stdio, over a
  buffered socket reader (dynamic line buffer, `\r` stripped,
  empty lines skipped after auth, mirroring main.c).
- Pairing: the FIRST line must be `tether/auth` with
  `params.token`. The token is compared in constant time
  (length-independent work, no early exit) against
  `cfg->pairing_token`. Success replies a result
  `{"authenticated":true}` for the request id and the connection
  proceeds to `tether_dispatch_line` with origin `"tailnet"` and
  an emit sink that sends the response line plus `'\n'`.
  Failure, a non-auth first line, or an unparseable first line:
  error reply `{"code":-32001,"message":"authentication failed"}`
  (id echoed when parseable, else null), the failure journaled as
  `listener / auth failed / connection dropped`, and the
  connection dropped. No dispatch happens before auth. The token
  and the attempted value never appear in the journal, any log,
  or any output (the smoke test greps for both).
- Kill switch: dispatch closes a live connection per line as on
  stdio (returns 1, listener closes). The accept loop also polls
  `tether_kill_switch_engaged` and does not serve new connections
  while `tether.stop` exists (100 ms poll; the listen socket is
  polled with a 200 ms select timeout so stop and the kill
  switch stay responsive).
- Journal: `listening <addr>:<port>` at start, `connect` /
  `disconnect` with the peer address only, `auth ok` with the
  peer address.
- `tether_listener_status`: `"off"`, `"listening <addr>:<port>"`,
  or `"connected <peer addr>"`, guarded by a mutex (POSIX) /
  SRWLOCK (Windows) so it is safe to call from the stdio thread
  while the listener thread runs.
- Platform split inside the one file: POSIX sockets + pthread;
  Winsock (WSAStartup in start, WSACleanup in stop/failure) +
  CreateThread on `_WIN32`. Pure C17, no external libraries.

## Coordinator wiring required (link libraries)

The Windows server link needs two libraries for listener.c,
without which the MinGW link fails with undefined references
(verified on the bench both ways):

- `ws2_32` (Winsock: socket/bind/listen/accept/send/recv,
  WSAStartup, inet_pton/inet_ntop)
- `iphlpapi` (GetAdaptersAddresses)

Add `-lws2_32 -liphlpapi` to the server target in
tests/build-check.sh, build.bat (MSVC: `ws2_32.lib iphlpapi.lib`),
and CMakeLists.txt as applicable. The POSIX link needs only
`-lpthread` where the platform requires it explicitly (glibc on
the bench links the server without it; add it if a target
complains).

## Verification on this branch (bench, Linux)

- Full native server build (main.c core.c tools.c json.c
  dispatch.c listener.c), `gcc -std=c17 -Wall -Wextra -O2`:
  warning-clean.
- MinGW cross-compile of listener.c alone
  (x86_64-w64-mingw32-gcc-win32, `-std=c17 -Wall -Wextra -O2 -c`):
  warning-clean.
- MinGW cross-compile of the full server WITH
  `-lws2_32 -liphlpapi`: warning-clean, links. Without the two
  libraries: link fails (undefined Winsock references), as
  expected — see the wiring section above.
- Existing tests/smoke.sh: all 29 checks passed.
- tests/smoke-listener.sh: 21 of 24 checks passed. The 3 failing
  checks are NOT listener defects; they assert Crew T's tools.c
  wiring, which is not in the foundation this branch is based
  on (integration order in PHASE2.md section 8 is T before L,
  so they should pass at L integration time — re-run
  smoke-listener there to confirm):
  1. "machine_status carries the listener line" and
  2. "machine_status reports listening on the test address":
     foundation tools.c `tool_machine_status` does not yet append
     `listener: <status>`; section 4 assigns that call to Crew T
     (tools.c via listener.h, calling tether_listener_status,
     which this branch provides and which returns
     `listening 127.0.0.1:<port>` while the smoke server runs).
  3. "pending request carries origin tailnet (four-field line)":
     foundation tools.c `tool_shell_exec` still calls the legacy
     `tether_permission_check` (three-field record). The refusal
     itself, the PENDING record, and the command in it all pass;
     the four-field form arrives when shell_exec moves to
     `tether_permission_check_from(cfg, origin, ...)` with the
     origin dispatch already passes into tether_tool_call.
  Every listener-owned check passes: wrong token dropped +
  journaled + token values never journaled, non-auth first line
  dropped, auth success, initialize after auth, gated refusal,
  kill switch closing an authenticated connection unanswered,
  connect/disconnect journaling, bind-override journaling.

## Not verified here (workstation list, per PHASE2.md section 9)

A real 100.64/10 bind on the workstation, a real tailnet client
connecting end to end, and the MSVC build through build.bat.
Bench proof used the 127.0.0.1 env hook only, as chartered.
