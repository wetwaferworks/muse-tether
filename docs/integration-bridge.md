# Muse Tether Phase 3: Bridge Crew Integration Note

Crew: Bridge (branch `phase3/bridge`). Contract: docs/CHAT-SPAN.md
sections 1, 2.2, 3, 5, 6, 7.2, 8; docs/TAILNET-CLIENT.md sections
3 and 4; docs/PHASE2.md section 4; app/agent.h (driver semantics
ported by specification). Vocabulary per the design: **implemented**
(code exists on this branch), **bench-verified** (proved by the
bench smoke below), **incomplete** (named as such).

## What was implemented

New directory `bridge/`, pure C17 (libc + POSIX OS APIs only;
`build.sh` is the one excepted non-C file). The bridge links
`server/json.c` / `server/json.h` read-only for parsing; no file
outside the crew's pen was edited.

| File | Contents |
| --- | --- |
| `bridge/main.c` | lifecycle, SIGTERM/SIGINT, the two leg supervisors (backoff 2/5/15/30/60 s, jittered up to +20%, forever), turn serialization (one turn at a time; a second turn mid-flight gets `chat/error` code `busy`), the full chat/1 turn flow, image inbox carriage, the Leg E rendezvous service |
| `bridge/config.c/h` | `bridge.conf` parsing and validation exactly per section 5.3: fail closed on an unparseable file; a missing leg key disables that leg with a journaled plain-language reason while the other leg runs; host keys must be dotted-quad IPv4 (name forms refused, with the reason stated) |
| `bridge/journal.c/h` | `bridge.journal` (config summary without secrets, leg events, turns, tool calls, driver events, protocol errors) and `chat-sessions/<session_id>.jsonl` in the app store's turn format (user turn at turn start; assistant turn at completion including partial text labeled with its state; tool turns with summaries and wire-capped texts) |
| `bridge/proxy.c/h` | HTTP CONNECT through the runtime proxy: `proxy=env3130` (default) reads `$HTTPS_PROXY` and changes only the port to 3130; explicit `host:port` for tests; `proxy=off` is direct TCP, journaled at every start; first attempt to a new address waits up to 120 s for the CONNECT answer (the approval pause is not a failure) |
| `bridge/chat_client.c/h` | Leg B: `chat/auth` first line with the chat token, `chat/hello` after auth (truthful driver/tools/sessions state), 20 s heartbeat pings, three missed pongs declare the leg down and redial |
| `bridge/mcp_client.c/h` | Leg C: `tether/auth` with the MCP token, MCP initialize, `tools/list` cached and verified against the server's nine tools by name, `tools/call` relayed on the tailnet connection (origin "tailnet" at the server), 60 s `machine_status` probe while believed up. No grant caching, no retry-on-refusal |
| `bridge/driver.c/h` | Leg D: oneshot and session drivers with agent.h semantics (marker/idle end-of-turn, exit-code honesty, stop kills only the in-flight process, 30 idle-minute reap, journal replay on session respawn, `driver_failing` after three crashes in ten minutes on one session) |
| `bridge/toolproto.c/h` | Leg E shared machinery: buffered line reading, JSON passthrough serialization, base64, the seed block (bridge preamble + configured `seed_file`s with plain header lines; paths and sizes journaled, contents never), tool summaries, cached-list validation |
| `bridge/mcp_shim.c` | `tether-mcp-shim`, the standalone stdio MCP server for class `mcp` drivers; forwards to the bridge over the bench-local rendezvous (Unix domain socket `<data dir>/bridge-tools.sock`, same-uid by filesystem permissions) |
| `bridge/bridge.conf.example` | every key from section 5.3, secret values blank |
| `tests/driver_double.c` | the scripted driver double (modes: tool, shell, plain, slow, session, images-btp); every reply is canned and labeled TEST DATA in its own text |
| `tests/smoke-bridge.sh` | the section 7.2 smoke, steps 1 to 6 |

Turn flow highlights, per the design: `chat/turn_ack` is sent
before the driver is touched; `chat/tool_call` is emitted before
a call is relayed on Leg C and `chat/tool_result` when it
answers; exactly one `chat/done` per accepted turn; result text
is capped at 64 KiB on the wire while the full text reaches the
driver; a Leg C failure at call time answers the driver locally
with the plain text "the Tether tool connection is down" (never
a fabricated or cached result) and a matching `is_error`
`chat/tool_result` toward the app; when Leg B drops mid-turn the
turn is journaled `aborted-by-peer` with its partial text
preserved and no `chat/done` is sent.

Listening-socket audit (section 6's claim): the only listener
created anywhere in `bridge/` is the Leg E rendezvous, a Unix
domain socket in the data directory. There is no TCP listener,
loopback or otherwise, in this branch. (The design also permits
a 127.0.0.1 ephemeral-port fallback where domain sockets are
unavailable; the bench has domain sockets, so the fallback was
not implemented — see Incomplete.)

## Build and run

```sh
bridge/build.sh            # writes build/tether-bridge and build/tether-mcp-shim
cp bridge/bridge.conf.example <data dir>/bridge.conf   # then fill it in there
MUSE_TETHER_BRIDGE_HOME=<data dir> build/tether-bridge
# or: build/tether-bridge /path/to/bridge.conf
```

`bridge.conf` holds both pairing tokens; it lives in protected
bench storage and never enters the repo. Stop with SIGTERM or
Ctrl-C: the bridge finishes the current journal write, closes
both legs, kills its session drivers, and exits.

Coordinator wiring proposed: add `./tests/smoke-bridge.sh` to
`tests/build-check.sh` after the listener smoke (it builds its
own server/bridge/double into `build/`).

## Bench verification: tests/smoke-bridge.sh

**Which rendezvous the smoke used: the scripted Leg A harness**
(a python harness inside the smoke script that plays chatd's
side of section 3: `chat/auth` first line or the connection is
dropped, `auth_result`, ping/pong, turn relay). `phase3/chatd`
had not landed when this crew ran (verified by ls-remote at
dispatch: only `main` existed), so per the design's step 2 the
scripted harness was used. The bridge itself is the real binary
in every phase; the server is the real bench-built
`tether-server` with `MUSE_TETHER_LISTEN_ADDR=127.0.0.1`.

Coverage map against design 7.2:

| Step | What the smoke asserts |
| --- | --- |
| 1. Bench-local server, Leg C | Server with listen=on + throwaway token on loopback; bridge with `proxy=off`, `server_host=127.0.0.1`. Leg C auth + initialize journaled; the `tools/list` cache is asserted name-by-name against the nine tools of `TETHER_TOOLS_JSON` (the bridge journal logs the cached names). |
| 2. Bench-local rendezvous, Leg B | Right token connects; wrong token is refused and journaled without the attempted value (the journal is grepped for the wrong value's absence); a non-auth first line gets an auth refusal from the scripted rendezvous and the connection is dropped; the bridge's 20 s heartbeat ping is observed and ponged; after the rendezvous closes the connection the bridge redials and re-authenticates (second hello seen); `chat/hello` truthfulness with an empty driver seat (`driver.configured` false, turn_ack `driver:"empty"`, done with the empty-seat error text). |
| 3. End-to-end turn | Oneshot btp double makes one `machine_status` call, then replies quoting it. Asserted in order: turn_ack, tool_call, tool_result, chunk(s), done ok; the server journal's `machine_status` line with `[tailnet]`; the bridge journal's turn and tool lines; the conversation journal's exactly three appended turns (user, tool, assistant). |
| 4. Gates | Server in ask-first, no grants: the double's `shell_exec` refusal reaches the driver as `is_error` with the server's "Permission not granted" text; the request lands in `permission-requests.log` as a four-field tailnet line; the server journal shows exactly two `shell_exec` dispatches across the refused and granted calls (no bridge retry). With the exact grant added, the same call succeeds. With `tether.stop` created, the next relayed call closes per dispatch semantics: the driver is answered with "the Tether tool connection is down", the bridge journal reports Leg C down, and a plain-double chat turn still completes tool-less with hello stating tools down. |
| 5. Session continuity | Session-mode btp double: two turns on one `session_id` share one pid; the driver is killed between turns; the third turn runs on a respawned process, an activity note names the respawn, and the respawned driver's first line of turn text is the seed header (journal replay ahead of the message). Stop: `chat/stop` mid-turn on the slow double yields done/stopped with the partial text kept and no orphan driver process (process counts compared before/after). |
| 6. Images | One small PNG: the inbox file `<chat_journal_dir>/<session>.img0.png` is byte-identical to what was sent; the plain double receives the `[attached images]` listing and done carries `images_delivered` `stdin`; the btp double receives the image block (name + base64 in its reply) and done carries `blocks`. |

Result at this branch's tip: **SMOKE-BRIDGE: all checks passed
(51 PASS, 0 FAIL)**, run against the pristine branch tree (the
smoke takes roughly three minutes, mostly the 20 s heartbeat
wait and the redial/backoff cycles). `tests/build-check.sh` on
this branch is fully green (BUILD CHECK: all passed; smoke
35/35, smoke-tools 28/28, smoke-listener 25/25, session 25,
panels 31/0, perms 139/0, settings 103/0, voice 49/49, both
Windows cross-compiles), proving no regressions in what exists.
(The format-truncation warnings visible in the native unit-test
builds come from pre-existing `app/config.c` / `app/panels.c`
on main, outside this crew's pen; the suites pass.)

## Incomplete / not claimed

- **The real chatd rendezvous.** The smoke's Leg A side is the
  scripted harness, not the ChatD crew's `chatd` (not landed at
  dispatch). Re-running step 2/3 against a real bench-built
  chatd is a coordinator integration step.
- **The proxy path itself** (CONNECT through port 3130 to a real
  tailnet address, with its per-address approval) is implemented
  but **not bench-verified**: the smoke runs `proxy=off` on
  loopback, per section 7.3's list of what bench proof cannot
  cover. Same for any production driver and any live
  conversation (section 10's list).
- **Class `mcp` with a real driver.** The shim and the
  rendezvous are implemented, and the shim was bench-checked
  manually against a running bridge + bench-local server:
  initialize answered, `tools/list` returned the nine tools
  from the bridge's cache, and a `tools/call` for
  `machine_status` was relayed on Leg C and answered. But no
  MCP-capable driver exists on the bench to seat, so no chat
  turn has been driven by an mcp-class driver; that remains
  implemented and shim-verified, not turn-verified.
- **Leg E loopback-TCP fallback** (127.0.0.1 ephemeral port
  recorded in `bridge-tools.port`) is not implemented: the bench
  has Unix domain sockets, which are the design's primary form.
- **Session-mode plain-class replay shape**: on respawn the
  bridge writes the seed block + transcript + new message to the
  new process's stdin as one block (the design's wording); a
  plain session driver that treats each line as a separate turn
  would see the replay as several messages. The verified
  session path is btp. Named here so nobody discovers it by
  surprise.
- **driver_failing** is implemented (three crashes in ten
  minutes on one session, turns refused until restart or 30
  idle minutes) but not exercised by the smoke; the crash and
  respawn path it builds on is exercised in step 5.
