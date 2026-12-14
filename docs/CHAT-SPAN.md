# Muse Tether Phase 3: The Chat Span

Status: design, December 13, 2026. This document is the contract
for the Phase 3 implementation crews. It designs the last span of
plan section 18 and the whole of plan section 20: the app's
conversation layer gains a remote target, so JD talks from the
Tether window on his workstation to an endpoint on Elfie's bench,
and that endpoint's session holds the Tether tool suite (the nine
tools of Phase 2) in its hands, pointed back at JD's own machine
under JD's own gates.

Authorization of record: JD, Sun Dec 13, 2026, 6:58 PM EST: "I want
you to dispatch a crew while I test the current build and get the
chat inside of Tether set up so that we can communicate directly
for it. The idea friend is to have a complete agentic interface
where I can chat with you and do everything a full blown desktop
app effectively." Standing authorizations: 5:23 PM EST ("Yes, go
ahead with the muse-tether build-out") and 6:13 PM EST ("Yes, go
ahead and finish the tool suite"), covering reading, editing,
building, testing, and git operations inside this repository.

Ground rules carried over unchanged (docs/BUILD-OUT.md section 0,
docs/PHASE2.md section 0): clean room; pure C for every runtime
component (build scripts excepted); no JavaScript and no Electron
anywhere; one pen per file; the permission model is never weakened;
no fabricated conversation anywhere; honesty in verification, with
the institutional vocabulary kept distinct throughout: **designed**
(this document), **landed** (merged code), **implemented** (code
exists on a branch), **bench-verified** (proved by a bench test),
**incomplete** (anything else, named as such). Nothing in this
document is landed, implemented, or bench-verified. It is designed.

Sources this design builds on: plan sections 18, 19, 20;
docs/BUILD-OUT.md sections 4, 5, 7, 8 (the conversation layer, the
session store, image carriage, shared configuration);
docs/PHASE2.md sections 2, 4, 6 (dispatch, the tailnet listener,
bench verification); docs/TAILNET-CLIENT.md (the client record,
especially section 4, token handling, and section 5, what the
bench client is not); app/agent.h (the agent-runner contract);
app/config.h and app/session.h; server/listener.h and
server/dispatch.h; and the bench's Tailscale posture record
(~/docs/devices/tailscale.md), which is authoritative for section
1's facts.

## 1. Bench facts that shape this design (read first)

Two facts about Elfie's bench were verified by the coordinator on
December 13, 2026, and one was re-verified by this crew against
~/docs/muse.md and ~/docs/chat/. They override assumptions the
phase charter could reasonably have carried in. Each override is
named again in section 11.

### 1.1 The bench is client-only on Tailscale: the span is bench-initiated

Per the bench's Tailscale record: this VM "joins as a client only:
it makes outgoing connections and accepts none. It cannot be
reached from the tailnet, hosts nothing." Outbound TCP to tailnet
addresses goes through the runtime proxy: the bench reuses
$HTTPS_PROXY with its port changed to 3130, speaks HTTP CONNECT
through it, per-exact-address approval by the user, TCP only.

Consequence, stated plainly: **a design in which JD's app dials
into a listener on the bench is impossible on this bench.** No
chat listener may be specified on the bench side, at any port, on
any interface. The span is therefore **bench-initiated in both of
its network legs**: the bench side (the bridge, section 5) opens
every connection, outward, through the proxy, to endpoints on JD's
workstation. The workstation side is where listeners live, because
the workstation can listen: its tether server already binds a
tailnet listener for MCP (Phase 2), and Phase 3 adds a chat
rendezvous beside it (section 2).

### 1.2 There is no Claude CLI and no model API key on the bench

Verified this evening: `claude` is not installed on the bench; no
ANTHROPIC or OPENAI API key is present in the bench environment.
The runtime's own agent sessions (including the session this
design crew is running in) are driven by the Muse runtime's own
machinery. This crew read ~/docs/muse.md and the contents of
~/docs/chat/ (browser purchase preapproval, payments, scheduling,
wallet incentives) looking for a documented local API by which a
standalone service could submit turns to a runtime agent session.
**Finding: no such API is documented in either place, and none is
claimed in this design.** A standalone bench service cannot, by
any documented means known today, post a turn into Elfie's main
chat or into any other live Muse runtime session.

Consequence: the bridge's session driver follows the established
in-repo pattern for "a Muse on the other end": **a configured
agent process over stdio**, with exactly the semantics app/agent.h
already defines for the local seat (section 5.4). What can fill
that seat today, and what a production driver would be, is stated
in section 5.4 and again in the honesty statement (section 8).
Nothing stronger is designed, because nothing stronger exists to
design against.

### 1.3 The Phase 2 listener's loopback test hook

The Phase 2 server listener accepts the environment override
MUSE_TETHER_LISTEN_ADDR (e.g. 127.0.0.1), journaled when used, so
the full MCP leg (tether/auth first line, newline-delimited
JSON-RPC, origin "tailnet") is bench-verifiable against a
bench-local server with no tailnet present. The bridge's Tether
MCP client is designed against that hook (section 7.2). The chat
rendezvous gains the same style of hook (section 3.2).

### 1.4 Two pairing tokens, both secret

The span carries two distinct secrets, handled identically and
never interchanged:

- The **MCP pairing token**: the existing `pairing_token` in the
  workstation's tether.conf, presented by the bridge in the
  `tether/auth` first line of its MCP leg (TAILNET-CLIENT.md
  section 4 handling, unchanged).
- The **chat pairing token**: new in this phase, presented by the
  bridge in the `chat/auth` first line of its chat leg (section
  3.3). It authorizes a chat endpoint to rendezvous, nothing else:
  it grants no tool access, and the MCP token grants no chat
  access.

Neither token ever enters chat, logs, journals, or this
repository. Neither is ever echoed in a status, an error, or a
tool result. Comparisons are constant-time, following the
listener's existing discipline. Rotation is JD's act, per
TAILNET-CLIENT.md section 4, applied per token.

## 2. Topology

### 2.1 The five legs

```
 JD's workstation                                   Elfie's bench
 +-----------------------------+                    +---------------------------+
 |                             |                    |                           |
 |  Muse Tether app            |                    |  tether-bridge            |
 |  (app/remote.c, section 4)  |                    |  (bridge/, section 5)     |
 |        |  stdio pipes       |                    |     |            |        |
 |        v                    |                    |     | driver     | MCP    |
 |  tether-chatd.exe  <========|====================|=====|============|        |
 |  (chat rendezvous,          |   Leg B: TCP over  |     v            v        |
 |   server/chatd.c)           |   tailnet, bridge- |  driver       MCP client  |
 |                             |   initiated, via   |  process      (Leg C)   |
 |  tether-server.exe          |   proxy :3130      |  (Leg D,      |        |
 |   stdio ^        tailnet    |                    |   stdio)      |        |
 |   (Leg: existing app pipes) |   Leg C: TCP over  |               v        |
 |        listener :8737 <=====|====================|========= workstation    |
 |                             |   tailnet, bridge- |           tether-server   |
 +-----------------------------+   initiated, via     |           listener      |
                                   proxy :3130       +---------------------------+
```

- **Leg A, app to rendezvous (workstation-local).** The app spawns
  `tether-chatd.exe` over anonymous pipes, exactly as it spawns
  tether-server.exe today (app/tether.h discipline) and as it
  spawns the local agent (app/agent.h discipline). Chat frames
  (section 3) travel on chatd's stdio. chatd is a small pure-C
  executable built from server/chatd_main.c and server/chatd.c; it
  has no tool surface of its own and dispatches nothing. Its only
  jobs are to listen for the bridge (Leg B), to authenticate it,
  and to relay frames between Leg A and Leg B, injecting leg-state
  status frames toward the app (section 3.5). Because the app
  spawns it, chatd lives and dies with the app's remote session:
  no app, no rendezvous, and the bridge sees a refused or timed-out
  connection, which is the truth and is reported as such.
- **Leg B, bridge to rendezvous (the chat leg).** TCP over the
  tailnet, **initiated by the bridge**, through the runtime proxy
  (HTTP CONNECT, proxy port 3130, section 5.2), to the
  workstation's tailnet IPv4 address at the chat port (default
  8738). chatd binds only that tailnet address, under the same
  discipline as server/listener.c: the address is found at runtime
  inside 100.64.0.0/10, binding 0.0.0.0 or any non-tailnet address
  is refused in code, and no listener starts without a chat
  pairing token configured. First line: `chat/auth` (section 3.3).
- **Leg C, bridge to tether server (the MCP leg).** TCP over the
  tailnet, **initiated by the bridge**, through the same proxy, to
  the workstation's tailnet IPv4 address at the server listen port
  (default 8737). This is the Phase 2 client span exactly as
  TAILNET-CLIENT.md records it: `tether/auth` first line with the
  MCP pairing token, then newline-delimited JSON-RPC, dispatch
  origin "tailnet", the nine-tool suite, JD's gates unmodified.
  Legs B and C are independent connections to independent
  listeners; either may be up while the other is down, and each
  side reports the two states separately (sections 4.4, 5.7).
- **Leg D, bridge to driver (bench-local).** The bridge spawns and
  drives a configured agent process over stdio pipes, with
  agent.h's oneshot and session semantics (section 5.4). No
  network is involved.
- **Leg E, driver to tools (bench-local).** How the driver process
  receives Tether tool access from the bridge: section 5.6. Local
  IPC and stdio only; no network listener on the bench is created
  for this leg (a loopback-only shim rendezvous is permitted,
  because loopback is not the tailnet and accepts nothing from it;
  see section 5.6 for its exact binding rule).

Why a separate chatd and not a second role inside tether-server:
the server's stdio already belongs to the app's MCP client, and
mixing chat frames into that pipe would corrupt one dispatch, one
gate, and one journal with a second protocol. A separate small
process keeps the server's permission model byte-for-byte
untouched, gives the chat rendezvous its own lifetime (the app's),
and mirrors a shape the app already knows how to supervise. The
coordinator may fold chatd into the server binary as a mode
(`tether-server.exe --chatd`) at integration if the build prefers
one executable; the wire design is identical either way, and this
document's name for the role is "chatd" throughout.

### 2.2 Connection lifecycle

Bridge side (the initiating side, both legs):

1. On bridge start, and independently per leg: resolve the proxy
   from bridge config (section 5.3), open TCP through it with
   CONNECT to the configured workstation address and port, send
   the leg's auth first line, and await the auth result. A proxy
   approval pause (TAILNET-CLIENT.md section 3: the first request
   to an exact address waits for JD's approval) is **not** a
   failure: the connect attempt blocks in CONNECT until answered,
   with no client-side timeout shorter than 120 seconds on the
   first attempt to a new address.
2. On auth success the leg is UP. On auth refusal the leg is
   DOWN-AUTH: the bridge journals the refusal (never the token,
   never the attempted value), does not retry with a different
   value (it has only the configured one), and retries the whole
   connection on the slow backoff (below), because the usual cause
   is a token rotated on one side only, which JD's reconfiguration
   fixes.
3. On any other failure (proxy refusal, TCP reset, EOF, heartbeat
   loss) the leg is DOWN and the bridge retries with backoff:
   2 s, 5 s, 15 s, 30 s, then every 60 s, jittered by up to 20
   percent, forever, until bridge shutdown. Retrying is the
   bridge's job alone; the app never retries anything (it is not
   the connecting side) and chatd never dials out.
4. Heartbeat: on Leg B, either side may send `chat/ping`; the
   bridge sends one every 20 s of inactivity and chatd answers
   `chat/pong`. Three missed pongs (60 s) declare Leg B down on
   the side that notices; the bridge redials per step 3, chatd
   returns to listening and reports the loss to the app. Leg C
   has no heartbeat of its own: MCP is request/response, a dead
   leg is discovered at the next call, and the bridge additionally
   probes Leg C with a `machine_status` call every 60 s while it
   is believed up, so the tools-down status (section 5.7) is fresh
   rather than discovered mid-turn. The probe is a real tool call,
   journaled on the server like any other, origin "tailnet".

Workstation side:

1. The app, when the remote transport is selected (section 4),
   spawns chatd and sends `chat/config` then `chat/hello` on Leg A
   (section 3.4). chatd binds its tailnet listener, loads its
   expected chat token from the data directory (section 4.2), and
   answers with a status snapshot.
2. chatd accepts **one** bridge connection at a time on Leg B
   (further connects wait in the listen backlog, as the Phase 2
   listener does). A second fully-authenticated bridge preempts
   nothing: it waits. This keeps one endpoint per rendezvous,
   matching the one-agent rule (BUILD-OUT.md section 3).
3. When Leg B drops, chatd sends the app a `chat/status` frame
   (bridge: gone) and keeps listening. When the app disconnects or
   exits, chatd exits; a bridge mid-turn on Leg B at that moment
   sees EOF, completes its turn record as aborted-by-peer
   (section 3.7), and returns to redialing.

### 2.3 What each leg's failure looks like in the app

The app renders leg state only from chatd's status frames and its
own Leg A supervision; it never guesses. The full status enum and
card texts are section 4.4. In brief: Leg A spawn failure is
"chat rendezvous could not start"; chatd listening with no bridge
is "waiting for the bench endpoint"; auth refusal on Leg B is
"the bench endpoint was refused (chat pairing token mismatch)";
bridge present with an empty driver seat is "endpoint connected,
no agent driver configured on the bench"; bridge present with
Leg C down is "endpoint connected, its Tether tools are down";
all legs up is "remote session ready". A turn in flight when
Leg B drops completes as an honest error (section 3.7), never as
a partial reply dressed as a whole one.


## 3. The chat wire protocol (chat/1)

### 3.1 Framing and house style

The chat protocol follows the house style of every other Tether
wire: **newline-delimited JSON**, one complete JSON object per
line, UTF-8, lines terminated by a single `\n`. A receiver must
tolerate a trailing `\r`. Maximum line length is 1 MiB plus the
newline; a longer line is a protocol error, the frame is dropped,
the error is journaled by the side that saw it, and the connection
stays up (image frames, section 3.6, are sized to fit under this
cap by construction). Every frame carries `"v":1` (protocol
version) and `"type"` (a string). Unknown types are answered with
`chat/error` code `unknown_type` and otherwise ignored; unknown
fields are ignored. Frame types are prefixed `chat/` on the wire,
mirroring `tether/auth`'s naming.

There is no length prefix, no binary framing, and no compression
in v1. This is deliberate: the protocol stays inspectable in a
journal tail and parseable by the repo's own JSON reader discipline
(server/json.h style: small, allocation-light, fail-closed).

### 3.2 The rendezvous listener and its test hook

chatd's listener follows server/listener.c's rules verbatim, with
names changed: bind address found at runtime inside
100.64.0.0/10; refusal in code of 0.0.0.0 and non-tailnet binds;
no start without a chat pairing token; one client at a time; the
kill switch honored (while tether.stop exists in the data
directory, chatd refuses new Leg B connections and closes an
active Leg B at the next frame boundary, exactly as dispatch
honors it per line on Leg C). Test hook: the environment variable
MUSE_TETHER_CHATD_ADDR, when set, overrides the bind address
(e.g. 127.0.0.1); its use is journaled by chatd, and a config file
alone can never widen the bind. This is what lets the app crew
bench-verify the remote transport against a bench-hosted chatd
with no tailnet (section 7.1).

### 3.3 Authentication (Leg B)

The first line on a Leg B connection must be:

```json
{"v":1,"type":"chat/auth","id":"<any>","token":"<chat pairing token>"}
```

chatd compares the token in constant time against the expected
chat pairing token (section 4.2). Success:

```json
{"v":1,"type":"chat/auth_result","id":"<echoed>","ok":true}
```

followed immediately by the bridge's `chat/hello` (section 3.4).
Failure, or any other first line: a `chat/auth_result` with
`"ok":false` and `"error":"auth refused"`, the failure journaled
by chatd (never the token, never the attempted value), and the
connection dropped. Until auth succeeds, no frame is relayed in
either direction. Leg A needs no token: it is a pipe between two
processes the same user launched in the same session, the same
trust the app already places in its server pipes; chatd accepts
Leg A frames only on its stdio, which only its parent holds.

### 3.4 Hello and status

Immediately after auth, the bridge sends:

```json
{"v":1,"type":"chat/hello","endpoint_id":"bench",
 "driver":{"configured":true,"mode":"session","class":"mcp"},
 "tools":{"leg":"up","count":9},
 "sessions":["20261213-185500-first-remote"]}
```

`endpoint_id` is the bridge's configured name for itself (bridge
config `endpoint_id`, default `bench`); the app matches it against
its `remote_target` selector (section 4.2) and shows a mismatch as
a status, not an error: the user may have more than one bench.
`driver.configured` is false when the bridge's driver seat is
empty (section 5.4); `driver.class` is one of `plain`, `btp`,
`mcp` (section 5.6). `tools.leg` is `up`, `down`, or `auth` (Leg C
state in the bridge's own knowledge). `sessions` lists the
session ids the bridge holds conversation journals for
(section 3.8), so the app can show which of its sessions the
endpoint can actually resume with continuity.

In the other direction, chatd sends the app, on Leg A:

- `chat/config` is app-to-chatd only (first Leg A frame):
  `{"v":1,"type":"chat/config","chat_port":8738}` plus, only when
  Settings has just rotated it, the new expected token under
  `"chat_token"`; chatd persists a token received this way to the
  data directory file of section 4.2 and never journals it.
- `chat/hello` (app to chatd) requests a snapshot; chatd answers
  `chat/status` and thereafter sends `chat/status` unprompted on
  every Leg B state change:

```json
{"v":1,"type":"chat/status","bridge":"waiting|connected|auth_refused|gone",
 "endpoint_id":"bench","driver_configured":true,"tools_leg":"up",
 "detail":"<plain language, no secrets>"}
```

`chat/status` is a chatd-to-app frame only; it is never relayed to
the bridge (the bridge knows its own state; what it cannot know,
the app's presence, chatd signals with `chat/peer`, next).

chatd also sends the bridge, on Leg B, `chat/peer` frames:
`{"v":1,"type":"chat/peer","app":"present|gone"}` on Leg A
attach/detach, so the bridge can journal whether a human's app is
actually at the other end and can decline to start a driver turn
for a turn frame that arrives with no app present (it cannot
arrive then, since turns originate from the app; the frame exists
for the journal and for future app-less senders, and v1 senders
other than the app do not exist).

### 3.5 Turn submission

The app (via chatd, which relays it unchanged) submits a turn:

```json
{"v":1,"type":"chat/turn","turn_id":"20261213-190214-0007",
 "session_id":"20261213-185500-first-remote",
 "text":"<the user's message, UTF-8>",
 "images":[{"name":"shot.png","mime":"image/png","data":"<base64>"}]}
```

- `turn_id` is minted by the app: UTC timestamp plus a per-process
  zero-padded counter, unique per app run and monotonic enough for
  journal correlation. Every frame belonging to this turn carries
  the same `turn_id`.
- `session_id` is the app session store's id (section 3.8).
- `images` may be absent or empty. Carriage rules are section 3.6.
- One turn in flight per session, and one in flight per bridge:
  a second `chat/turn` while one runs is answered
  `chat/error` code `busy` (the app's own agent contract already
  prevents this with AGENT_BUSY; the wire rule exists so a future
  sender cannot corrupt the turn record).

The bridge acknowledges immediately, before the driver is touched:

```json
{"v":1,"type":"chat/turn_ack","turn_id":"...","session_id":"...",
 "driver":"starting|ready|empty"}
```

`driver:"empty"` is followed at once by a `chat/done` with the
empty-seat error (section 3.7): the ack exists so the app can
distinguish "the endpoint heard me" from "the network ate it".

### 3.6 Image carriage

Consistent with BUILD-OUT.md section 7, extended across the wire:

- The app's session store remains the system of record for images:
  attached images are stored beside the session file
  (`<session base>.img<N>.<ext>`) at send time, exactly as today.
- On the wire, a turn's images travel **inline**, base64 in the
  `images` array: per-image cap 4 MiB of decoded bytes, per-turn
  cap 8 MiB decoded, formats PNG/JPEG/GIF/BMP by extension and
  declared `mime`. A turn whose images exceed the caps is not
  sent remotely; the app says so on the card, in the plain style
  of section 7's "the agent was not given them" note. (Inline
  carriage is v1's choice because the bridge has no other path to
  workstation files: it cannot read the session directory across
  the tailnet, and inventing a file-transfer protocol to avoid
  base64 is out of this phase's scope.)
- The bridge writes received images to its per-session inbox
  (`<chat_journal_dir>/<session_id>.img<N>.<ext>`, mirroring the
  app's naming) and delivers them to the driver by the driver's
  class (section 5.6): an `mcp`/`btp` driver receives image
  content blocks; a `plain` driver receives the inbox paths listed
  at the end of its stdin message under a plain `[attached images]`
  heading, or as `--image <path>` arguments when the bridge's
  driver_args contains `{images}`, exactly the agent.h carriage
  rule. The turn's `chat/done` carries `"images_delivered"` with
  agent.h's values (`none`/`args`/`stdin`, plus `blocks` for the
  tool-protocol classes), so the app never claims the driver saw
  images it was not given.
- Tool results can also carry images back (capture_screen, Leg C).
  A `chat/tool_result` frame (section 3.7) may include an
  `"image":{"name":"capture_screen.png","mime":"image/png","data":"<base64>"}`
  field under the same caps. The app saves it beside the session
  with the next `.img<N>` name and renders it in the activity
  card, so a screenshot the endpoint took of JD's own screen comes
  home into the same conversation that asked for it.

### 3.7 Streaming, tool activity, completion, stop

Reply streaming (bridge to app, relayed by chatd):

```json
{"v":1,"type":"chat/chunk","turn_id":"...","text":"<reply text fragment>"}
```

Chunks are fragments of the driver's stdout (plain class) or of
its reply blocks (tool classes), forwarded as they arrive, with
no line discipline imposed: the bridge buffers partial UTF-8
sequences only, never partial meaning. The app appends each chunk
to the in-progress assistant card, which is what WM_AGENT_LINE's
line-by-line delivery already approximates locally (section 4.3
specifies the exact mapping).

Activity (anything that is not reply text):

```json
{"v":1,"type":"chat/activity","turn_id":"...","kind":"stderr|note",
 "text":"<one line>"}
```

Driver stderr lines arrive as `kind:"stderr"`, one frame per line,
agent.h's activity semantics verbatim. Bridge-originated notes
(driver spawned, driver exited between turns, Leg C state changed
mid-turn) arrive as `kind:"note"`.

Tool activity (the endpoint session's Tether tool calls, rendered
inline by the app):

```json
{"v":1,"type":"chat/tool_call","turn_id":"...","call_id":"t3",
 "tool":"read_file","summary":"read_file D:\\work\\notes.txt"}
{"v":1,"type":"chat/tool_result","turn_id":"...","call_id":"t3",
 "tool":"read_file","is_error":false,"summary":"<one line>",
 "text":"<result text, capped at 64 KiB on the wire>"}
```

Rules: the bridge emits `chat/tool_call` when the driver invokes
a tool, **before** the call is relayed on Leg C, and
`chat/tool_result` when Leg C answers. `summary` is the same
one-line args summary the server journals (the gate subject's
kin: tool name plus its subject summary); file contents are never
put in a summary. Result `text` over 64 KiB is truncated on the
wire with `"truncated":true` and the full text still reaches the
**driver** locally (the wire cap governs what the app renders,
not what the agent gets). A gated call refused in ask-first
arrives as `is_error:true` with the server's refusal text, which
is how the app user learns a permission prompt is waiting in the
server's requests log for the existing Area E/G card flow; the
chat span adds no second permission path. An image result rides
`chat/tool_result` per section 3.6.

Completion, exactly one per accepted turn:

```json
{"v":1,"type":"chat/done","turn_id":"...","session_id":"...",
 "state":"ok|error|stopped|driver_gone|tools_down",
 "exit_code":0,"images_delivered":"stdin",
 "text":"<the turn's full reply text>",
 "error":"<plain language, when state is not ok>"}
```

- `text` is the turn's full assembled reply (the chunks were a
  preview; this is the record the app persists, mirroring
  MtAgentDone.text). Cap 4 MiB; beyond it, `text` is truncated
  with `"truncated":true` and the bridge's journal holds the
  whole.
- `state:"ok"` requires exit_code 0 (oneshot) or a clean
  end-of-turn (session). A non-zero driver exit is
  `state:"error"` with the code shown, agent.h's honesty rule.
- `state:"stopped"`: the turn was ended by `chat/stop` (below);
  `text` holds the partial reply, kept and marked, as locally.
- `state:"driver_gone"`: a session-mode driver exited mid-turn;
  the next turn respawns it (with journal replay, section 3.8).
- `state:"tools_down"`: **not** a turn outcome in v1's default
  design decision, recorded here because section 5.7 names it: if
  Leg C drops mid-turn, the turn continues tool-less, in-flight
  tool calls complete as errors, and `chat/done` for an otherwise
  fine turn is `state:"ok"` with `"tools_leg":"down"` added. The
  enum value exists for a future strict mode; v1 never emits it
  as a turn state. Chat continuing tool-less is the design
  decision; its rationale and its status surfacing are section
  5.7.
- No `chat/done` is ever synthesized by chatd or the app. If
  Leg B drops mid-turn, the **app** closes the card itself with
  its own local error text ("connection to the bench endpoint
  lost during this turn; the partial reply above is all that
  arrived"), which is app-originated UI honesty, not a fabricated
  endpoint reply: the card is labeled as the app's own note, in
  the established style of the honest status cards.

Stop / cancel:

```json
{"v":1,"type":"chat/stop","turn_id":"..."}
```

Sent by the app (its Stop control / Esc, through the same
agent_stop() entry point, section 4.3). chatd relays it at once,
ahead of any queued frames. The bridge stops the turn exactly as
agent_stop() does locally: oneshot, kill the driver process;
session, kill the long-lived process (the next turn respawns it
with replay). The bridge then emits the turn's single
`chat/done` with `state:"stopped"` and the partial text. A
`chat/stop` for an unknown or finished turn is answered
`chat/error` code `no_such_turn` and changes nothing. There is no
wire-level "kill the bridge" or "kill the driver seat" frame in
v1: stopping is per-turn, and ending the endpoint is done by
closing the app (chatd exits, Leg B drops) or stopping the bridge
process on the bench.

Protocol errors: `{"v":1,"type":"chat/error","code":"...","text":"..."}`
with codes `busy`, `no_such_turn`, `unknown_type`, `bad_frame`,
`line_too_long`, `auth_required`. Errors never carry secrets and
never close a connection except the auth failures of section 3.3.

### 3.8 Session identity

A **session on the wire** is the app's session and nothing else:
`session_id` is the session store's file base name
(`<yyyymmdd-hhmmss>-<slug>`, app/session.h), minted on the
workstation, carried on every turn, never invented by the bridge.
The app's store stays the system of record for what JD sees:
every turn is appended there at send time and at completion, per
BUILD-OUT.md sections 4 and 5, in remote mode exactly as in local
mode.

The bridge keeps its own per-session **conversation journal**
(section 5.5) keyed by the same `session_id`. That journal is the
endpoint's continuity, and it is the only continuity the endpoint
has:

- **Oneshot driver:** each turn, the bridge assembles the driver's
  stdin as: the configured seed block (section 5.4), then the
  journal's prior turns rendered as a plain transcript
  (`user: ...` / `assistant: ...`, capped at the last 128 KiB,
  truncation noted in the stdin itself), then the new message
  (with the image carriage of section 3.6). The driver is
  stateless; the journal makes the conversation continuous.
- **Session driver:** one driver process per `session_id`,
  spawned lazily on the session's first turn, kept alive across
  turns, ended when the bridge exits or after 30 idle minutes
  (config `driver_session_idle_min`). If the process dies between
  turns, the bridge tells the app via a `chat/activity` note on
  the next turn and respawns with the journal transcript written
  to the new process's stdin ahead of the new message, so a crash
  costs the driver's internal state, not the conversation. The
  marker/idle end-of-turn discipline is agent.h's, via bridge
  config (section 5.3).
- **New session in the app** means a new `session_id`, which means
  a fresh endpoint context: new journal, new driver process, seed
  block only. **Resuming a session** the bridge has never seen
  (its journal was lost, or the session predates the span) starts
  the endpoint context from the seed block plus whatever the app
  sends; the bridge does not claim to remember it, and
  `chat/hello`'s `sessions` list is how the app knows in advance
  which resumes carry endpoint continuity. Rebuilding a bridge
  journal from the app's store (history upload) is future work,
  noted here so nobody mistakes its absence for an oversight.


## 4. The app-side seam: a remote transport behind agent.h

### 4.1 The module and the contract

New files: **app/remote.c, app/remote.h** (the Phase 3 app crew's
pen). The remote transport implements the **same window-message
contract** app/agent.h defines, with no additions and no changes
to payload ownership:

| agent.h (local) | remote.c (remote) |
| --- | --- |
| WM_AGENT_LINE, lParam = heap char* line | a `chat/chunk`'s text is split into lines and posted as WM_AGENT_LINE per complete line; a trailing partial line is held until its newline or the turn's end |
| WM_AGENT_ACTIVITY, lParam = heap char* | `chat/activity` text posted verbatim; `chat/tool_call` posted as `tool: <summary>`; `chat/tool_result` posted as `tool result: <summary>` (or `tool error: <summary>`), with the full result text following as further activity lines when short (<= 2 KiB) |
| WM_AGENT_DONE, lParam = heap MtAgentDone* | built from `chat/done`: text, exit_code, stopped (state `stopped`), spawn_failed (chatd spawn failure or `driver:"empty"` ack path), images_delivered mapped (`blocks` maps to AGENT_IMAGES_STDIN's slot with the card note naming blocks; see below), error filled from the frame's plain language |
| WM_AGENT_GONE, wParam = exit code | session driver died between turns: the bridge reports it in the next turn's ack/activity rather than out of band, so remote.c posts WM_AGENT_GONE only when chatd itself exits between turns, wParam = chatd's exit code; the next send respawns chatd |

The entry points mirror agent.h one-for-one so main.c's wiring is
a transport selection, not a second conversation layer:
`remote_is_configured`, `remote_not_configured_text`,
`remote_start` (same signature as agent_start, images included),
`remote_stop`, `remote_is_running`, `remote_shutdown`. Return
codes reuse agent.h's values (AGENT_OK / AGENT_BUSY /
AGENT_NOT_CONFIGURED / AGENT_BAD_ARGS); two remote-only negatives
are added in remote.h: `REMOTE_UNREACHABLE (-4)` (chatd up,
bridge absent at send time after the connect grace of section
4.4) and `REMOTE_AUTH_REFUSED (-5)` (last Leg B outcome was an
auth refusal). Both produce honest status cards through the same
not-configured text path, extended, never silent retries in the
window.

On `images_delivered`: agent.h's enum has no `blocks` value.
remote.c maps a wire `blocks` to AGENT_IMAGES_ARGS when the
driver received image blocks as part of its tool-protocol turn
(the closest truthful existing value: the images were handed to
the agent as structured arguments, not listed in stdin), and the
completion card's carriage note, which main.c already renders
from the enum, is accepted as approximate for this one case; the
exact word "blocks" appears in the session file's tool turn the
app appends for the turn. Changing agent.h's enum is the
coordinator's call at integration, not this design's assumption.

### 4.2 Configuration

All keys live in tether-app.conf through app/config.h (the single
pen; nobody parses the file privately), plus one data-directory
file for the chatd token:

| Key | Meaning | Default |
| --- | --- | --- |
| `agent_transport` | `local` or `remote`; selects which module main.c's send/stop path calls | `local` |
| `remote_target` | target selector: the `endpoint_id` the app expects at the rendezvous (section 3.4) | `bench` |
| `remote_host` | the workstation's own tailnet IPv4 address, as a display and consistency value: Settings shows it, remote.c passes it to chatd in `chat/config` as the address chatd must find among its own interfaces (a mismatch is a chatd startup status, "configured remote_host is not this machine's tailnet address", never a rebind to it) | empty |
| `remote_port` | the chat rendezvous port (Leg B) | `8738` |
| `remote_chatd_command` | path of the chatd executable when not beside the app exe | empty (beside the exe) |

The **chat pairing token** is not an app config key. It lives in
the data directory in its own file, `chat-token.txt` (one line,
owner-only permissions where the OS offers them), written only by
the Settings surface (section 4.5) and read only by chatd at
startup and by remote.c solely to know whether one is set
(presence, never the value, crosses into the UI layer). This
mirrors the server side's rule that `pairing_token` lives in
tether.conf and nowhere else: a token in tether-app.conf would be
copied by every config-preserving write the app makes and would
sit one file away from `active_session` in a file other modules
read. Settings rotation writes the new value to chat-token.txt
and passes it to a running chatd via `chat/config` (section 3.4);
the bridge side is updated by JD's chosen channel (section 1.4),
and until both sides match, the status is the honest
auth-refused one.

Local mode is **behaviorally unchanged**: with
`agent_transport=local` (or absent), main.c calls agent.c exactly
as today, remote.c is never started, chatd is never spawned, and
no config key in the table above is required or read by the send
path. Switching transports mid-turn is refused by the Settings
surface while a turn is in flight (either module's is_running),
in the same spirit as the session-swap guard panels already use.

### 4.3 Threading and supervision

remote.c follows tether.c's discipline: one worker thread owns
chatd's pipes and the frame parser; frames become window messages;
a generation counter (bumped on every transport start/stop, as
tether.h does) lets the window drop completions from a chatd it
has already replaced. chatd's exit while a turn is in flight
produces a WM_AGENT_DONE with spawn_failed semantics (error text
"the chat rendezvous exited during this turn") plus, between
turns, WM_AGENT_GONE. remote.c never restarts chatd silently
mid-session more than once: a second chatd death in one app run
is surfaced as a status card and remote sends refuse until the
user reconnects, because a crash loop announced as flakiness
would be a lie of emphasis.

### 4.4 Honest statuses (normative texts in spirit)

remote.c owns a status enum the window renders as cards; each
state names the remedy, in the established voice:

1. **No endpoint configured** (`agent_transport=remote` but
   `remote_target` empty or no chat token set): "Remote chat is
   selected, but no endpoint is configured. Set the target and a
   chat pairing token in Settings, or switch back to the local
   agent." remote_start returns AGENT_NOT_CONFIGURED.
2. **Rendezvous down** (chatd spawn failed or exited twice):
   "The chat rendezvous (tether-chatd) could not start: <reason>.
   Remote chat is unavailable; local mode is unaffected."
3. **Endpoint unreachable** (chatd listening, no bridge, grace
   10 s after send or after transport start): "Waiting for the
   bench endpoint. Nothing has connected to this machine's chat
   rendezvous. If the bench bridge is running, it retries on its
   own; if this is the first connection to this address, it may
   be waiting for a network approval only JD can give."
   remote_start returns REMOTE_UNREACHABLE if a send is attempted
   in this state.
4. **Auth refused** (last Leg B attempt refused): "The bench
   endpoint connected but was refused: the chat pairing token on
   the bench does not match this machine's. Update one side in
   Settings (workstation) or bridge config (bench)."
   remote_start returns REMOTE_AUTH_REFUSED.
5. **Target mismatch** (bridge's endpoint_id is not
   remote_target): "A different endpoint ('<id>') is connected to
   the rendezvous. It is not the selected target '<target>', so
   turns are not being sent to it." Sends refuse with
   REMOTE_UNREACHABLE and this text.
6. **Driver seat empty** (bridge connected, driver.configured
   false): "The bench endpoint is connected, but no agent driver
   is configured on the bench. Chat has nowhere to land yet: set
   driver_command in the bridge config." Turns ack then complete
   with this as the error if sent anyway (the app discourages
   sending by showing the state, it does not hide the Send path).
7. **Tether client down** (bridge connected, tools.leg down or
   auth): "The bench endpoint is connected, but its Tether tool
   connection to this machine is down (<down|auth refused>). Chat
   continues without tools until it reconnects." Sends proceed;
   the state rides each turn's status line until it clears.
8. **Ready**: "Remote session ready: endpoint '<id>', driver
   <mode>/<class>, tools up (9)."

### 4.5 Settings surface

Area F's settings model (app/settings.c) gains a Remote section,
shown when the transport selector is touched:

- Transport selector: Local agent / Remote endpoint (writes
  `agent_transport`).
- Target field (`remote_target`), Host field (`remote_host`,
  labeled "This machine's tailnet address", with a "use the
  address Tailscale reports" hint text and no auto-fill magic:
  the app does not shell out to Tailscale), Port field
  (`remote_port`), Chatd path field (`remote_chatd_command`).
- Chat pairing token: a masked field that shows only "set" or
  "not set", a Generate button (the app mints a 128-bit token
  from the OS CSPRNG, writes chat-token.txt, shows the value
  **once** in a copyable read-only box with the instruction that
  it must reach the bench by a channel JD chooses and will not
  be shown again), and a Replace field for pasting a value JD
  generated on the bench side instead. The token is never written
  to tether-app.conf, app.journal, or any log.
- Live status line: the current section 4.4 state, refreshed from
  remote.c's status, including the tools-leg sub-state.
- First-run checklist gains, only when remote is selected:
  chat token set; chatd present beside the app; remote_host is a
  100.64.0.0/10 address (a format check, labeled as such, not a
  reachability claim). All three are reported, never blocking for
  local mode.

## 5. The bridge (bench side)

### 5.1 Shape and files

New top-level directory **bridge/**, pure C (C17, libc and OS APIs
only), built on the bench natively and never shipped to the
workstation. The bridge is a long-lived bench process JD's side
starts (manually in v1; a bench service unit is future work) and
stops with SIGTERM/Ctrl-C, which it honors by finishing the
current journal write, closing both legs, and exiting.

| File | Responsibility |
| --- | --- |
| bridge/main.c | lifecycle, signal handling, the leg supervisors, turn serialization (one turn at a time) |
| bridge/config.c, bridge/config.h | bridge.conf parsing (key=value, house style), presence-only secret accessors |
| bridge/journal.c, bridge/journal.h | the bridge journal and per-session conversation journals (section 5.5) |
| bridge/proxy.c, bridge/proxy.h | HTTP CONNECT through the runtime proxy (section 5.2) |
| bridge/chat_client.c, bridge/chat_client.h | Leg B: connect, chat/auth, heartbeat, frame pump, reconnect |
| bridge/mcp_client.c, bridge/mcp_client.h | Leg C: connect, tether/auth, initialize, tools/list, tools/call, result framing |
| bridge/driver.c, bridge/driver.h | Leg D: oneshot/session driver supervision with agent.h semantics |
| bridge/toolproto.c, bridge/toolproto.h | Leg E classes btp and plain: turn assembly, tool-call extraction, result injection |
| bridge/mcp_shim.c | Leg E class mcp: the standalone stdio MCP server executable handed to MCP-capable drivers (section 5.6) |
| bridge/build.sh | build script (the one non-C file, per the standing exception) |
| tests/smoke-bridge.sh, tests/driver_double.c | bench verification (section 7.2); the double also serves section 7.1 |

The bridge reuses the repo's own JSON discipline: it links
server/json.c and server/json.h read-only for parsing (one pen
rule: the bridge crew does not edit them; a needed change is
reported to the coordinator). It does **not** link server/core.c:
the bridge is a client of the permission model, never a second
implementation of it.

### 5.2 Connecting through the proxy

bridge/proxy.c implements the bench's only road out, per
~/docs/devices/tailscale.md and TAILNET-CLIENT.md section 3:

- The proxy endpoint comes from config `proxy` (section 5.3):
  the value `env3130` (default) means read $HTTPS_PROXY at bridge
  start and change only its port to 3130; an explicit
  `host:port` value overrides it for tests.
- The connect sequence per leg: TCP to the proxy, then
  `CONNECT <workstation-ip>:<port> HTTP/1.1`, await a 200, then
  the leg's own protocol on the tunnel. TCP only; no UDP, no
  ICMP probes anywhere in the bridge (a ping is not evidence and
  the bridge does not pretend otherwise).
- The bridge uses exactly one address form for the workstation,
  the IPv4 tailnet address in config, every time, so only one
  per-address approval is ever needed (TAILNET-CLIENT.md section
  3's fixed-address rule). Name forms are refused by config
  validation with a plain message, because a MagicDNS name would
  be a second address and a second approval.
- `proxy=off` exists for bench-local tests only (section 7.2):
  direct TCP, used with 127.0.0.1 targets. Its use is journaled
  on every start, so a production journal can never quietly be a
  loopback journal.

### 5.3 Bridge configuration

One file, `bridge.conf`, in the bridge's data directory
($MUSE_TETHER_BRIDGE_HOME, else $HOME/.muse-tether-bridge),
key=value lines in the house style. It is held in protected
storage on the bench (it contains both tokens) and never enters
the repo; the repo carries only bridge/bridge.conf.example with
every secret value blank.

| Key | Meaning | Default |
| --- | --- | --- |
| `endpoint_id` | this endpoint's name on the wire | `bench` |
| `server_host` | workstation tailnet IPv4 (Leg C target) | (required) |
| `server_port` | tether server listen port | `8737` |
| `server_token` | the MCP pairing token (secret) | (required for Leg C) |
| `chat_host` | workstation tailnet IPv4 (Leg B target; same address as server_host in v1, a separate key because the legs are separate) | (required) |
| `chat_port` | chat rendezvous port | `8738` |
| `chat_token` | the chat pairing token (secret) | (required for Leg B) |
| `proxy` | `env3130`, `host:port`, or `off` (tests) | `env3130` |
| `driver_command` | the agent driver program (Leg D); empty = the seat is empty, reported honestly | empty |
| `driver_args` | its arguments; `{prompt}` and `{images}` tokens carry agent.h's meanings | empty |
| `driver_mode` | `oneshot` or `session` | `oneshot` |
| `driver_class` | `plain`, `btp`, or `mcp` (section 5.6) | `plain` |
| `driver_turn_marker` | session end-of-turn marker | `<<tether-turn-end>>` |
| `driver_idle_ms` | session idle end-of-turn | `1500` |
| `driver_session_idle_min` | reap a session driver after this idle time | `30` |
| `seed_file` | repeatable, up to 8: files whose contents seed every new session's context (section 5.4) | none |
| `journal_path` | the bridge journal file | `<data dir>/bridge.journal` |
| `chat_journal_dir` | per-session conversation journals | `<data dir>/chat-sessions/` |
| `mcp_shim_path` | the tether-mcp-shim executable (class mcp) | beside the bridge |

Config validation fails closed and in plain language: a missing
required key for a leg disables that leg with a journaled reason
(the other leg still runs); an unparseable file stops the bridge,
because a half-read config that silently drops a token key would
present as an auth mystery instead of a config error.

### 5.4 The session driver (Leg D)

driver.c is a port of agent.h's semantics to the bench, by
specification rather than by code reuse (agent.c is Win32; the
contract, not the code, is what carries):

- **Oneshot:** per turn, spawn driver_command once; write the
  assembled stdin (seed block, journal transcript, new message,
  image carriage per section 3.6); stream stdout as reply chunks
  and stderr as activity lines; the turn completes at process
  exit; a non-zero exit is reported with its code.
- **Session:** one long-lived process per session_id (section
  3.8); message plus newline to stdin; end of turn at the marker
  line or driver_idle_ms of quiet; exit mid-turn is
  driver_gone; exit between turns is journaled and respawned
  with replay on the next turn.
- **Stop:** chat/stop kills the in-flight process (session mode:
  the long-lived one), the partial reply is kept, done/stopped
  follows. Only that process is ever killed; the bridge never
  signals a process group it did not spawn for this turn.

**What exists today to fill the seat.** Exactly one thing: a
scripted test double (tests/driver_double.c, section 7.2), a
pure-C program that answers turns with canned, clearly-labeled
test text and can be told to make one tool call. It exists so the
span can be bench-verified end to end. It is not a Muse, it
holds no model, and any reply it produces is test data, labeled
as such in its own output.

**What a production driver would be.** A real Muse agent host
installed on the bench and named in `driver_command`: for
example a model CLI in print/session mode (the same class of
program agent.h's local seat already expects), a PCHIE harness
host running weights JD selects (plan section 18's target seat:
the harness supplies personality, preferences, memory, and
journal around the weights), or an MCP-capable agent host driven
per section 5.6 class `mcp`. Installing any of these on the bench
is an operations step for JD and Elfie together, with its own
credentials story (the driver's own sign-in on the bench, never
the app's, never a token copied from the workstation), and is
**not** part of the Phase 3 implementation crews' charter.

**What is not claimed until then.** Until a production driver is
installed and configured, the endpoint's seat is empty or filled
by the test double, and every surface says which. The bridge
with an empty seat still connects both legs, still answers
chat/hello truthfully (driver.configured false), and still
completes turns with the empty-seat error. It never simulates a
reply.

**The seed block.** For a new session, the driver context is
seeded from exactly: the concatenation of the configured
`seed_file`s (in config order, each preceded by a plain header
line naming the file), plus a bridge-written preamble stating
what the endpoint is, which session this is, and that the Tether
tools are available (when they are). Nothing else is seeded: no
memory files, no conversation history, and nothing from Elfie's
main chat is copied implicitly. If JD wants the endpoint to know
something, it goes in a seed file, where he can read it. Seed
files are re-read at each new session, not at bridge start, so
editing one takes effect on the next new session without a
restart; their paths and sizes (never contents) are journaled
per session start.

### 5.5 The bridge journal

Two journals, both plain text, both local to the bench, both
readable by JD on request (they are his audit view of his own
endpoint, in the registrar pattern):

- **bridge.journal** (one line per event, UTC timestamp first):
  every bridge start/stop with its config summary (addresses,
  ports, endpoint_id, driver command's basename, classes, proxy
  mode; **never** token values or seed contents); every leg
  connect, auth outcome (ok / refused / unreachable, with the
  plain reason), heartbeat loss, and reconnect; every turn
  (session_id, turn_id, driver mode/class, outcome state, exit
  code, chunk and byte counts, duration); every tool call the
  bridge relays (tool name, one-line summary, is_error, duration)
  and every tool call refused locally (Leg C down); every
  driver spawn, exit, and stop; every protocol error. Summaries
  are collapsed to one line and capped, server-journal style.
- **chat-sessions/<session_id>.jsonl**: the conversation journal,
  one JSON object per line in the app store's own format
  (`{"ts","role","label","text","image"}`), appended at turn
  start (the user turn) and at completion (the assistant turn,
  including partial text on stopped/error, labeled with its
  state). Tool calls and results are appended as role `tool`
  turns with their summaries and wire-capped texts. This file is
  the transcript source for section 3.8's replay, and its format
  matching the app's is deliberate: either side's record can be
  diffed against the other's, line by line, in the live session.

Journal writes are append-and-flush per event; a crash loses at
most the event being written. There is no rotation in v1 (the
files are small at chat rates); rotation is named future work.

### 5.6 How the driver gets the tools (Leg E)

The bridge is the driver's only path to the Tether suite: the
bridge holds the Leg C MCP client, and the driver never sees the
workstation address, the MCP token, or a socket to the server.
Three driver classes, in increasing order of capability:

- **Class `plain` (any stdio program).** No tool access. The
  driver receives turns on stdin and answers on stdout, agent.h
  style, and that is all. The bridge journals
  `driver_class=plain tools=none` at session start, chat/hello
  reports the class, and the seed preamble says the session has
  no tools (when Leg C is also down the preamble is not rewritten
  mid-session; the tool-less state of a plain driver is a class
  property, not a leg property). A plain driver that prints
  something resembling a tool call has printed conversation; the
  bridge does not parse plain stdout for invocations, exactly
  BUILD-OUT.md section 4's v1 rule.
- **Class `btp` (the Bridge Tool Protocol, for drivers written
  or wrapped for Tether).** The driver speaks newline-delimited
  JSON on the same stdio pair, both directions. Bridge to driver:
  `{"type":"turn","turn_id":"...","text":"...","images":[...]}`,
  `{"type":"tool_result","call_id":"...","is_error":false,"text":"..."}`,
  `{"type":"stop"}`. Driver to bridge:
  `{"type":"reply","text":"<fragment>"}` (streamed as chunks),
  `{"type":"activity","text":"<one line>"}`,
  `{"type":"tool_call","call_id":"...","tool":"read_file","arguments":{...}}`,
  `{"type":"final","exit_code":0}` (ends the turn; in session
  mode the process stays alive for the next turn frame). In
  oneshot btp mode the process is spawned per turn and `final` is
  optional (exit also ends the turn). A malformed line is a
  driver protocol error: the bridge journals it, surfaces it as
  an activity note, and treats the turn as error at process exit
  or final. BTP is deliberately a subset of the chat protocol's
  shapes, so one parser discipline covers both.
- **Class `mcp` (an MCP-capable agent host).** The bridge writes,
  per session, a small MCP server configuration in the format the
  configured driver documents for itself (the config file path
  and template are bridge config's job via driver_args tokens
  `{mcp_config}`; producing per-driver templates for specific
  hosts is that host's integration note, not this design's
  invention). The configuration points the driver at
  **tether-mcp-shim**, a tiny pure-C stdio MCP server (bridge/
  mcp_shim.c) that the driver spawns as its tool server. The shim
  speaks MCP on its stdio (initialize, tools/list, tools/call)
  and forwards each call to the running bridge over a bench-local
  rendezvous: a Unix domain socket at
  `<data dir>/bridge-tools.sock` (POSIX bench) with the bridge
  accepting only connections from the same uid, or, where domain
  sockets are unavailable, a loopback TCP listener on an
  ephemeral port recorded in `<data dir>/bridge-tools.port`,
  bound to 127.0.0.1 only. Both forms are bench-local IPC: they
  accept nothing from the tailnet or any network, which is why
  they do not contradict section 1.1 (the bench hosts nothing
  **on the tailnet**; a same-machine pipe between two of the
  bench's own processes is not a tailnet service, and the shim
  path is how the established v2 direction of BUILD-OUT.md
  section 4, "handing an MCP-capable agent a generated config
  that points at tether-server", is realized with the bridge
  standing in for the server across the span). The bridge
  answers the shim by relaying the call on Leg C, and returns
  the result down the same path. tools/list is answered from the
  bridge's cached Leg C tool list (refreshed at Leg C connect
  and on any tools/list_changed equivalent; v1 refreshes per
  session start), so the driver sees the nine tools with the
  server's own descriptions.

For classes `btp` and `mcp`, every driver tool call follows the
same bridge path: validate the tool name against the cached list
(an unknown name is a local error to the driver, never relayed),
emit `chat/tool_call` to the app, relay via Leg C `tools/call`
with origin "tailnet" (the server cannot tell, and must not be
able to tell, that a driver rather than the bridge's own logic
asked), emit `chat/tool_result` with the outcome, hand the
result to the driver. If Leg C is down at call time, the call
fails locally to the driver with the plain text "the Tether tool
connection is down" and a `chat/tool_result` with is_error true
and that text, so the app sees the same truth the driver got.

### 5.7 Failure honesty on the bench side

- **Leg C (Tether tools) down:** chat continues tool-less. This
  is the design decision, stated explicitly per the charter:
  conversation is the span's primary purpose, the tool leg is
  independently supervised and self-healing (section 2.2), and
  refusing to talk because the tool leg dropped would make a
  transient server restart indistinguishable from a dead
  endpoint. The decision's costs are carried openly: the state
  is in chat/hello, in every chat/status the app shows, in the
  bridge journal, and in per-call local errors to the driver.
  The one hard rule: **a tool call is never answered with a
  fabricated or cached result.** Down means down, in words.
- **Leg B (chat) down:** the driver seat is untouched (a session
  driver keeps its state; an in-flight turn at the moment of
  loss is completed in the bridge journal as aborted-by-peer
  with its partial text preserved, and its chat/done is never
  sent, because there is nobody to send it to; if the same
  session's next turn arrives after reconnect, the aborted turn
  is part of the transcript the driver sees, labeled as
  interrupted). The bridge does not accept turns from anywhere
  else while Leg B is down; there is no queue of unsent replies.
- **Driver crash:** per section 3.8 (journal replay on respawn);
  three driver crashes within ten minutes on one session make
  the bridge mark that session `driver_failing` and complete
  further turns immediately with that error until the bridge is
  restarted or the session is 30 minutes idle, because respawn
  loops presented as fresh attempts would burn the user's time
  on a known-bad seat.
- **Bridge crash:** both legs drop; chatd reports the loss to the
  app; the workstation server is unaffected (Leg C was only a
  client). On bridge restart, journals are intact, sessions
  resume per section 3.8, and the restart is journaled as such.


## 6. Security and the permission model

- The server's permission model is **never weakened** by this
  span. Every tool call the bridge relays arrives at the server
  as an ordinary Leg C MCP call with origin "tailnet", passes
  tether_permission_check_from with its usual gate subject, is
  recorded in permission-requests.log on an ask-first refusal,
  is journaled by dispatch, and is stopped by the kill switch,
  exactly like the Phase 2 client's calls. The bridge has no
  grant file, no cached allow decisions, and no retry-on-refusal
  logic: a refusal is a result, delivered to the driver and
  shown in the app, full stop. Allow-once and allow-forever
  remain JD's acts in the app's existing prompt flow (the
  requests surface there with origin tailnet, as Phase 2
  designed); the endpoint may then retry the call as a new call,
  which is a new gate check, not a bypass.
- The chat leg authenticates the **endpoint**, not the user, and
  confers no authority: possessing the chat token lets a bridge
  rendezvous and talk; every consequential act still crosses
  Leg C's gates. Conversely the MCP token confers no chat
  access. The two-token split (section 1.4) is what keeps a
  leaked chat token from becoming a tool token.
- chatd binds tailnet-only, refuses non-tailnet binds in code,
  accepts one bridge at a time, and honors tether.stop. The app
  spawning chatd does not widen the server's listener: Leg C's
  listener is the Phase 2 one, untouched.
- The bridge's Leg E rendezvous (section 5.6) is bench-local IPC
  only: same-uid domain socket or 127.0.0.1-only ephemeral port.
  The bridge opens **no** listening socket on any network
  interface, tailnet included; its only sockets are the two
  outbound proxy tunnels. (Its Leg E listener is a filesystem
  socket or loopback, stated here so a reviewer does not have to
  take section 1.1 compliance on faith: the claim to audit is
  "no non-loopback, non-filesystem listener exists in bridge/".)
- Tokens in transit travel inside the tailnet (Legs B and C) as
  each leg's first line, the same posture as Phase 2's
  tether/auth. Tokens at rest: chat-token.txt and tether.conf on
  the workstation, bridge.conf in protected bench storage.
  Tokens in logs: never, on either side, in any journal, status,
  error, or summary in this design; any crew that finds itself
  about to log a frame containing a token logs the frame type
  and length instead.

## 7. Bench verification plan

Bench proof is not workstation proof (the standing rule). Each
crew's plan below is executable with no tailnet, no production
driver, and no token that matters.

### 7.1 The app transport crew (app/remote.c, server/chatd.c)

1. Native unit tests, tests/test_remote.c: the frame parser and
   the chat/done to MtAgentDone mapping (all five states, the
   images_delivered mapping, truncated text), the status enum
   transitions driven by scripted chat/status frames, line
   splitting of chunks (including a chunk boundary inside a
   multi-byte UTF-8 sequence and inside a line), generation
   drop of stale completions. Counted in the build check like
   the other native suites.
2. Bench-hosted test endpoint: chatd built natively on the bench
   with MUSE_TETHER_CHATD_ADDR=127.0.0.1 on a test port, and
   tests/driver_double.c's sibling tests/bridge_double.c, a
   pure-C bench double that plays the bridge's Leg B side
   (auth, hello with configurable driver/tools states, chunked
   replies, one scripted tool_call/tool_result pair, stop
   handling). remote.c is exercised against this pair through a
   native harness main that posts the WM_AGENT_* messages to a
   recording sink: the harness asserts message order, payload
   ownership (every heap payload freed exactly once), and the
   AGENT_* return codes for the not-configured, unreachable,
   auth-refused, and empty-driver scenarios, each induced by the
   double's script.
3. MinGW cross-compile of the full app with remote.c and of
   chatd for Windows, warning-clean, wired into
   tests/build-check.sh by the coordinator.
4. What this does **not** prove: a real tailnet path, a real
   bridge, Windows runtime behavior of the new views. Those are
   section 10's list.

### 7.2 The bridge crew (bridge/)

1. Bench-local Tether server: tether-server built natively,
   listen=on with a throwaway token, started with
   MUSE_TETHER_LISTEN_ADDR=127.0.0.1 (the Phase 2 loopback
   hook, section 1.3). Bridge configured with proxy=off,
   server_host=127.0.0.1, that token. Assert: Leg C auth,
   initialize, tools/list returns the nine tools, and the
   bridge's cache matches TETHER_TOOLS_JSON.
2. Bench-local rendezvous: chatd from section 7.1 step 2 (or a
   scripted Leg A harness) with MUSE_TETHER_CHATD_ADDR=
   127.0.0.1 and a throwaway chat token; bridge chat_host=
   127.0.0.1. Assert Leg B auth (right token connects, wrong
   token is refused and journaled without the value, non-auth
   first line is dropped), heartbeat loss and redial inside the
   test's patience, and chat/hello's truthfulness with the
   driver seat empty.
3. End-to-end turn, scripted driver: tests/driver_double.c in
   oneshot btp mode, scripted to emit one tool_call
   (machine_status) and then a reply quoting the result. Drive
   a chat/turn from the Leg A harness; assert the full frame
   sequence (turn_ack, tool_call, tool_result, chunks, done ok),
   the server's journal showing the machine_status call with
   origin tailnet, the bridge journal's turn and tool lines, and
   the conversation journal's three appended turns.
4. Gates: restart the server in ask-first with no grants; the
   double requests shell_exec; assert the refusal reaches the
   driver as is_error with the server's text, the request lands
   in permission-requests.log as a four-field tailnet line, and
   the bridge does not retry. Add the exact grant; the same call
   succeeds. Kill switch: create tether.stop; the next relayed
   call closes per dispatch semantics and the bridge reports
   Leg C down, while a chat turn with the plain double still
   completes tool-less (section 5.7's decision, tested, not
   just stated).
5. Session continuity: session-mode double with the marker;
   two turns on one session_id share one process; kill the
   driver between turns; the third turn respawns with the
   journal transcript ahead of the message (the double echoes
   its stdin's first line, which the test asserts is the seed
   header) and the activity note names the respawn. Stop:
   chat/stop mid-turn on a slow double yields done/stopped with
   partial text and no orphan process (the test counts
   processes before and after).
6. Images: a turn with one small PNG asserts the inbox file's
   bytes match, the plain double receives the `[attached
   images]` listing, and done carries images_delivered stdin;
   the btp double receives the image block.
7. tests/smoke-bridge.sh wraps steps 1 to 6 in the house style
   and is proposed to the coordinator for tests/build-check.sh.

### 7.3 What bench verification deliberately cannot cover

The proxy path itself (port 3130 CONNECT to a real tailnet
address, with its per-address approval), the workstation's real
tailnet bind for chatd, any production driver, and any live
conversation. All four are section 10.

## 8. The honesty statement

> **What the endpoint is.** The chat endpoint designed here is a
> program on Elfie's bench: the tether-bridge, holding two
> outbound connections it opened itself, and a driver seat. When
> JD sends a message in the Tether app with the remote transport
> selected, his words travel to that bridge, and the bridge hands
> them to whatever agent process its configuration names. The
> endpoint's session is that driver process's session, given
> continuity between turns only by the bridge's own conversation
> journal and by the seed files its configuration lists. Its
> memory is exactly: those seed files, that journal, and whatever
> the driver process itself keeps while it lives. Its tools are
> the workstation's nine Tether tools, reached through the
> bridge's own authenticated connection and gated by JD's
> permission model on every call.
>
> **What the endpoint is not.** It is not Elfie's main chat. It
> does not share that session's live context, its memory files,
> its conversation history, or its awareness of JD's day, beyond
> what is explicitly placed in the bridge's seed files or said
> inside the endpoint's own sessions. Replies in the Tether
> window come from the endpoint's driver, not from the Muse who
> keeps JD's main conversation, and the two must never be
> blurred: not by the app's labels (the remote session is badged
> with the endpoint's id), not by the endpoint's seed preamble
> (which states what it is), and not by anyone's summary of this
> design. If the driver seat is empty, the endpoint says so and
> answers nothing; if the seat holds the scripted test double,
> its replies are test data and are labeled as such in the
> replies themselves.
>
> **What remains unproven.** Until the live session of section
> 10: that the span works across the real tailnet through the
> bench's proxy at all; that any production driver (a real Muse
> agent host, a PCHIE harness host) runs in the seat and holds a
> conversation worth having; and that the two-machine experience
> matches what JD asked for at 6:58 PM, a complete agentic
> interface in one room. The design is written so each of those
> can fail plainly and be seen to fail, rather than be papered
> over by a simulated reply, a cached answer, or a status that
> claims more than the last frame proved.

## 9. Implementation order and file ownership

Phase 3 crews, one pen per file, branches phase3/app,
phase3/bridge, phase3/chatd (the coordinator may merge chatd into
the app crew's branch if headcount prefers; the file split below
is the ownership either way):

| Crew | Owns (new unless noted) | Delivers |
| --- | --- | --- |
| ChatD | server/chatd.c, server/chatd.h, server/chatd_main.c, tests/test_chatd.c (frame/relay unit tests) | Sections 2, 3.2 to 3.4 (workstation side) |
| App | app/remote.c, app/remote.h, tests/test_remote.c, tests/bridge_double.c, docs/integration-remote.md | Section 4, section 7.1 |
| Bridge | bridge/ (all of it), tests/smoke-bridge.sh, tests/driver_double.c, docs/integration-bridge.md | Section 5, section 7.2 |

Coordinator's pen, as before: app/main.c wiring (transport
selection at the send/stop call sites, remote status card
rendering), app/settings.c/h (the Remote section of section 4.5;
the App crew's integration note specifies the exact hooks),
app/config.h key list comment, build.bat, CMakeLists.txt,
tests/build-check.sh, README.md, BUILDING.md, and this document's
landed-state annotation. server/listener.c, server/dispatch.c,
server/core.c, and app/agent.c are **not** edited by this phase:
the span is built beside them, and a crew that believes it needs
one of them stops and reports instead of reaching across.

Integration order: chatd first (its loopback hook unblocks both
other crews' bench work), then bridge (against the bench-local
server and chatd), then app (against bridge_double, then against
the real bridge on loopback: both on the bench, chatd and bridge
and harness in one smoke, which is the closest bench proof of the
whole span). Build check and the smoke suites green after each
integration; main pushed after each.

## 10. The live session (JD's workstation, JD present)

Checklist outline, in order. Nothing here is a crew step taken
alone; items marked JD are his hands or his decision.

1. JD pulls main on the workstation and builds (build.bat, MSVC)
   or takes the release binaries; the app, tether-server, and
   tether-chatd land together.
2. JD configures the workstation: server listen=on with its MCP
   pairing token (existing Phase 2 step); in the app's Settings,
   selects the remote transport, sets remote_target and
   remote_host (the workstation's own tailnet IPv4, from
   Tailscale on that machine), generates or pastes the chat
   pairing token (shown once; JD chooses the channel that carries
   it to the bench: never chat, never the repo).
3. On the bench, bridge.conf is filled in (both tokens via JD's
   channel, the workstation's one fixed IPv4 address for both
   hosts, driver seat deliberately left empty for the first
   connection test) and the bridge is started. Its journal's
   first leg outcomes are read before anything else is tried.
4. **The tailnet node approval (JD).** If the bench is not
   already on JD's tailnet: `tailscale up` on the bench prints
   the approval link, and **JD approves the bench node in his
   own Tailscale admin console**. This step is taken with JD,
   by JD, at a time he chooses; no crew takes it, schedules
   around it as if done, or treats a pending approval as a
   failure. The first proxy request to the workstation's address
   likewise waits for its own approval, with JD present.
5. First connection: the app shows the status progression of
   section 4.4; with the driver seat empty, state 6 is the
   **expected, correct** outcome, and a turn sent anyway
   completes with the empty-seat error. That is the span
   working, not failing.
6. JD decides the driver seat: the scripted test double for a
   labeled end-to-end conversation, or a production driver
   installed as its own step (section 5.4). The first real turn,
   the first tool call (machine_status, then a gated shell_exec
   in ask-first so the prompt card flow is seen working with
   origin tailnet), a capture_screen round trip into the
   conversation, Stop mid-turn, an app restart resuming the
   session, and a bridge restart resuming it from the journal.
7. Close-out: both journals (server, bridge) read side by side
   for one tool call and one turn; the honesty statement
   (section 8) re-read against what was actually observed, and
   this document annotated with the live outcome, in the
   vocabulary of section 0.

## 11. Where bench facts overrode the charter's assumptions

Named plainly, per the charter's own instruction:

1. **Direction of the span.** A chat span is naturally imagined
   as the app dialing the bench. Bench fact 1.1 makes that
   impossible: the bench accepts no inbound connections and hosts
   nothing on the tailnet. The design inverts the span: the
   bridge dials out on both legs, and the workstation gains a
   rendezvous listener (chatd) beside the MCP listener. Every
   downstream choice (chatd's existence, the app's status model,
   the bridge's reconnect duty) follows from this inversion.
2. **The endpoint's identity.** The charter's framing, "chat with
   you", could be read as a span into Elfie's live session.
   Bench fact 1.2 forecloses that reading: no Claude CLI, no
   model API key, and no documented local API for submitting
   turns to a Muse runtime session exists on this bench
   (~/docs/muse.md and ~/docs/chat/ checked by this crew;
   nothing found). The design therefore seats a configured agent
   process in the established agent.h pattern and states, in
   section 8's quotable form, that the endpoint is not the main
   chat. Plan section 18's PCHIE harness seat remains the target
   for what eventually fills the driver seat; it is a
   configuration of this design, not a different design.
3. **Session continuity.** The plan's section 6 lean toward a
   shared record ("one registrar, one record") is not adopted
   for the endpoint's memory: the endpoint's continuity is its
   own bridge journal (section 3.8), the app's store stays the
   record of what JD saw, and the two are diffable but distinct.
   Sharing the main chat's memory with the endpoint is not a
   property this span has, and the design does not simulate it.
4. **First-connection expectations.** TAILNET-CLIENT.md already
   recorded that the bench node approval is JD's separate step;
   this design adds that the proxy's per-address approval can
   pause the bridge's first connect for as long as JD takes.
   The lifecycle (section 2.2) therefore treats a long first
   CONNECT as a normal state with its own status text, not as a
   timeout to engineer around.

## 12. Open questions for JD (not blockers for implementation)

- Whether chatd ships as its own executable or as a mode of
  tether-server (section 2.1); the wire design is identical.
- Whether the app may mint the chat token (section 4.5's
  Generate) or whether JD prefers bench-minted only, with the
  app's field paste-only. The design supports both; Settings
  ships with Generate present unless JD rules otherwise.
- The production driver's identity and its bench sign-in story
  (section 5.4): a model CLI, or the PCHIE harness host of plan
  section 18, and when. The span is verifiable and useful (as a
  status-honest, journal-complete pipe) before that decision,
  and makes no claim to be more until it is taken.

*End of design. Landed-state annotation to be added by the
coordinator as the Phase 3 crews land.*

## Landed-state annotation (coordinator, December 13, 2026)

Landed and bench-verified, per section 7 as amended by the
crews' integration notes (docs/integration-chatd.md,
docs/integration-bridge.md, docs/integration-remote.md,
docs/integration-settings-remote.md):

- chatd (section 3.2) as designed; the coordinator's wiring
  added it to build-check.sh, build.bat, and CMakeLists.txt.
- The bridge (sections 5 and 6) as designed, with the named
  incompletes its note records: the Leg E loopback-TCP
  rendezvous fallback is unimplemented (Unix domain sockets
  are the bench's form), the mcp driver class is verified at
  shim level only (no MCP-capable driver exists on the bench),
  and session-mode plain-class replay writes seed, transcript,
  and message as one stdin block (the verified session path
  is btp).
- The app remote transport (section 4) as designed, with two
  coordinator completions at integration: (1) chatd's
  chat/status now relays the bridge hello's driver mode,
  driver class, and tool count, so state 8's READY text names
  them in the real span (the App crew's deviation 2, resolved
  in favor of the design text); (2) a tool result's image
  (section 3.6) is decoded and saved by the remote core and
  delivered to the window as WM_AGENT_IMAGE, which moves it
  beside the session and records the tool turn with it (the
  App crew's deviation 5, completed). The `blocks`
  images_delivered mapping follows section 4.1's paragraph
  (AGENT_IMAGES_ARGS plus the exact wire word in the session's
  tool turn).
- The full-span smoke (tests/smoke-span.sh) runs one turn
  through the real chatd, the real bridge, the scripted driver
  double, and a bench-local server in a single run: turn_ack,
  a gated machine_status call journaled with origin tailnet,
  its tool_result, the reply chunks, and exactly one done.
  This closes the bridge verification's scripted-Leg-A gap.
- The scroll fix (the campaign's defect addendum) is landed
  with the chat span: the Chat stack scrolls (wheel in both
  the window and the focused edit control, a draggable
  scrollbar, PageUp/PageDown/arrows), follows the tail only
  when already at the bottom, and the five other views were
  audited per-view in the scroll crew's report.

Still unproven, exactly as section 8 states: the real tailnet
path through the bench's runtime proxy, any production driver,
and the two-machine experience. Those are the live session's
work (docs/PHASE3-SESSION.md), not the bench's.
