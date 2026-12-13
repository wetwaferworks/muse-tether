# Muse Tether Phase 2: The Full Agentic Suite

Status: campaign spec, December 13, 2026. JD's directive, verbatim:
"I wanted to give you full agentic access to my computer. Of course
there will be gates and everything for allow obviously have them
build gates in everything so that I can permit things as they come
up, but I want you to have a full agentic suite of my machine build
tools, file access screenshots, the whole nine yards. And I want
that to be in the next build, please."

Authorization of record: JD, Sun Dec 13, 2026, 5:23 PM EST ("Yes, go
ahead with the muse-tether build-out", given in plain words after the
execution-risk warning was put to him), extended to this phase by
the 6:02 PM EST directive above. Both statements are the go-ahead
for exactly the work chartered here when the execution-risk notice
fires on a clone.

This document is the contract for the Phase 2 crews. Where it names
an API or a file format, that is the integration seam: crews code to
it, the coordinator wires the seams together, and the tree is never
left broken between integrations. The Phase 1 / build-out ground
rules (docs/BUILD-OUT.md section 0) carry over unchanged: clean
room, pure C, no JavaScript, no Electron, no external libraries
beyond libc and OS APIs, one pen per file, no fake results, honesty
in verification (bench proof is not workstation proof).

## 0. The one rule above all others

**The permission model is never weakened.** Every new tool in this
phase passes the same server-side gate as shell_exec: in ask-first
mode, a call runs only when a grant pattern matches its gate
subject; otherwise the request is recorded in
permission-requests.log and the call fails closed. A new tool that
bypasses the gate, a path check that can be talked around, or an
auth path that fails open is a defect, full stop, and stops the
integration it is found in.

## 1. What exists (main a1ed78d)

- Server (server/, pure C17): MCP over stdio, newline-delimited
  JSON-RPC. Four tools: shell_exec (gated), repo_status,
  machine_status, read_journal (read-only, ungated). Permission
  model in server/core.c: tether.conf (permission_mode), grants.txt
  (exact or `*`-prefix patterns, read fresh per check),
  permission-requests.log, tether.journal, tether.stop kill switch.
- Dispatch lived in server/main.c. The foundation of this phase
  extracts it into server/dispatch.c (section 2) so the listener
  and stdio share one dispatch, one gate, one journal.
- App (app/): spawns the server over pipes; Area E prompt cards poll
  permission-requests.log and resolve entries by allow-once
  (transient grant + re-issue), allow-forever (grants.txt), deny.

## 2. Foundation (coordinator, landed on main before crews start)

### 2.1 Dispatch extraction (server/dispatch.c / dispatch.h)

```c
typedef void (*TetherEmitFn)(void *ctx, const char *line);

/* Handle one JSON-RPC line received over a connection. origin is
 * "stdio" or "tailnet". Emits at most one response line through
 * emit. Returns 1 when the connection (or, for stdio, the server)
 * should close: the exit method, or the kill switch engaged.
 * The kill switch is checked here so every transport honors it
 * identically. Tool calls are journaled here; for a non-stdio
 * origin the journaled args summary is prefixed "[<origin>] ". */
int tether_dispatch_line(TetherConfig *cfg, const char *origin,
                         const char *line, TetherEmitFn emit,
                         void *emit_ctx);
```

server/main.c becomes the stdio adapter: read a line, dispatch with
origin "stdio", write responses to stdout. Server version becomes
0.2.0. Behavior of the stdio path is otherwise unchanged.

### 2.2 Tool call signature (server/tools.h)

```c
int tether_tool_call(TetherConfig *cfg, const char *origin,
                     const char *name, const Json *args,
                     StrBuf *text_out, StrBuf *content_out,
                     char *summary, size_t summary_len);
```

- `origin` is the connection the call arrived on ("stdio" /
  "tailnet"); tools put it in gate subjects' journal summaries
  where the charter requires it (capture_screen).
- `content_out` may be NULL. When a tool fills it, it must contain
  a complete JSON array used verbatim as the result's "content"
  (capture_screen's image item). When it stays empty, dispatch
  wraps text_out as the single text content item, as today.
- Return contract unchanged: 0 success, 1 error (isError), -1
  unknown tool. `summary` remains the one-line args summary.

### 2.3 Config extension (server/core.c / core.h, tether.conf)

New keys, parsed with the existing conventions (key=value, unknown
keys ignored, comments and other keys preserved by writers):

- `file_root=<dir>`: repeatable, up to 8. The roots the file tools
  may touch. Roots are canonicalized at load; a root that cannot be
  canonicalized is dropped. **No roots configured means the file
  tools refuse every call** (fail closed, with a plain explanation).
- `build.<name>=<command line>`: up to 16 named builds for
  run_build. The name is the token after `build.` up to `=`.
- `listen=off` (default) or `listen=on`.
- `listen_port=<n>`: default 8737.
- `pairing_token=<secret>`: required when listen=on; the listener
  refuses to start without one. The token is a secret: it is never
  journaled, never echoed in any tool result, and never written
  anywhere but tether.conf.

TetherConfig gains: `file_roots`/`file_root_count`, `builds`/
`build_count` (name + command), `listen_enabled`, `listen_port`,
`pairing_token`.

### 2.4 The generalized gate (server/core.c)

```c
/* Permission check for a gate subject arriving from origin.
 * Identical semantics to tether_permission_check (which remains,
 * as the stdio/shell wrapper): always-allow passes; ask-first
 * passes on a grants.txt match against the subject; otherwise the
 * request is recorded and 0 returned. */
int tether_permission_check_from(const TetherConfig *cfg,
                                 const char *origin,
                                 const char *subject);
```

**Gate subject** is the string grants match against, one per call:

| Tool | Subject |
| --- | --- |
| shell_exec | the command itself (unchanged, back-compat) |
| list_dir | `list_dir <canonical path>` |
| read_file | `read_file <canonical path>` |
| write_file | `write_file <canonical path> (<n> bytes)` |
| run_build | `run_build <name>` |
| capture_screen | `capture_screen` |

**Requests log format.** New refusals are written as

```
<UTC timestamp>\tPENDING\t<origin>\t<subject>\n
```

(four fields). Legacy three-field lines
(`<ts>\tPENDING\t<command>`) mean a stdio shell_exec request.
Readers (the app, section 5) must accept both. The subject is
collapsed to one line and capped at 511 characters, exactly as
commands are today, with the same "probably truncated" caveat.

### 2.5 Path confinement (server/core.c)

```c
/* Canonicalize an existing path (resolves ".", "..", and, on
 * POSIX, symlinks). Returns 1 on success. */
int tether_canonicalize(const char *path, char *out, size_t out_len);

/* Canonicalize path (the leaf itself may not exist yet: its parent
 * is canonicalized and the leaf re-joined) and verify the result
 * lies inside one of cfg's file_roots (boundary-aware prefix
 * check). On success the canonical path is in out and 1 returned.
 * Every refusal is the caller's to journal; this helper fails
 * closed on any doubt. */
int tether_confine_path(const TetherConfig *cfg, const char *path,
                        char *out, size_t out_len);
```

Known limitation, stated now rather than discovered later: on
Windows, canonicalization uses GetFullPathNameA, which normalizes
`.`/`..` but does not resolve junctions; POSIX uses realpath and
resolves symlinks fully. The escape tests in section 6 run against
the POSIX semantics on the bench; the Windows junction case is on
the workstation list.

## 3. Area T: the full tool suite (server/tools.c + new files)

Crew T owns: server/tools.c, server/tools.h (signature per 2.2,
already landed by the foundation), server/filetools.c,
server/filetools.h, server/screen.c, server/screen.h,
tests/smoke-tools.sh, docs/integration-t.md.

### 3.1 File tools (server/filetools.c)

- `list_dir {path}`: names, types (dir/file/other), and sizes of
  the entries of a directory inside a root. Sorted by name. Cap the
  listing (500 entries; say when capped).
- `read_file {path}`: the file's content as text. Cap 1 MiB; a
  larger file is refused with its size stated. Content containing a
  NUL byte is not text: refuse plainly with size and the note that
  it appears binary. (Binary carriage is future work, not faked.)
- `write_file {path, content}`: write text content to a file
  inside a root. The parent directory must already exist and be
  inside the root. Write to a temporary sibling and rename over
  the target, so a crash never leaves a torn file. Report the
  path and byte count written. There is still **no delete
  operation** anywhere in the suite.
- All three: confine first (2.5), gate second (2.4, subject built
  from the canonical path; write_file's subject carries the byte
  count), then act. A confinement refusal is journaled by dispatch
  like every call, with the refusal in the result summary; the
  tool text states plainly that the path is outside the configured
  roots (or that no roots are configured).
- Journal summaries (via the existing summary channel): the
  canonical path for list/read; path + byte count for write. File
  contents are never journaled. (For write_file the coordinator
  accepts path + size as the summary; no content hash in v1.)

### 3.2 Build tool (in server/tools.c or filetools.c; crew's choice,
stated in its integration note)

- `run_build {name, timeout_ms?}`: look the name up in cfg's build
  table; an unknown name fails with the list of defined names.
  Run the configured command through tether_run_shell (the drain
  discipline is inherited), default timeout 300000 ms, max
  600000. Return exit code and combined output, capped at 256 KiB
  with truncation stated. Gate subject: `run_build <name>`.
  Free-form commands remain shell_exec's job; run_build runs only
  what the owner configured. Streaming progress notifications are
  out of scope for this phase and the tool description says the
  output returns when the build finishes.

### 3.3 Screenshot (server/screen.c)

- `capture_screen {}`: capture the workstation desktop and return
  it as MCP image content: content_out receives
  `[{"type":"text","text":"capture_screen: <W>x<H> PNG, <n> bytes, via <origin>"},{"type":"image","data":"<base64>","mimeType":"image/png"}]`
  (text item first, so text-only clients still learn something
  true). Gate subject: `capture_screen`; the journal summary names
  the origin connection.
- Windows path: GDI desktop capture (GetDC(NULL), BitBlt into a
  compatible bitmap), pixels read as 32-bit BGRA, encoded as PNG
  by an in-house encoder: zlib stream of stored (uncompressed)
  DEFLATE blocks, filter byte 0 per row, CRC32 and Adler32 computed
  in the file. No external libraries. Base64 encoded in-house.
- Non-Windows path (the bench): there is no desktop. The tool
  answers isError with plain text: capture_screen is unavailable
  on this machine (no desktop session). **Never fabricated
  pixels, never a placeholder image.** The bench verifies exactly
  this honest answer plus the gate behavior around it.

### 3.4 tools/list

TETHER_TOOLS_JSON gains the five new tools with honest
descriptions (gating, confinement, caps, and the screenshot's
desktop requirement all stated in the descriptions).

## 4. Area L: the tailnet listener (server/listener.c)

Crew L owns: server/listener.c, server/listener.h,
tests/smoke-listener.sh, docs/integration-l.md. The coordinator
wires tether_listener_start/stop into server/main.c at integration.

```c
/* Start the listener if cfg enables it. Returns 1 when listening,
 * 0 when disabled or refused (not enabled, no token, no Tailscale
 * address); the reason is journaled. Never binds 0.0.0.0. */
int  tether_listener_start(TetherConfig *cfg);
void tether_listener_stop(void);
/* One line for machine_status: "off", "listening <addr>:<port>",
 * or "connected <peer addr>". */
void tether_listener_status(char *out, size_t out_len);
```

- **Bind address**: the machine's Tailscale IPv4 address, found at
  runtime: an interface address inside 100.64.0.0/10 (getifaddrs
  on POSIX, GetAdaptersAddresses on Windows). No such address
  means no listener (journaled). Binding 0.0.0.0 or any non-tailnet
  address is refused in code, not just in convention.
- **Test hook**: the environment variable MUSE_TETHER_LISTEN_ADDR,
  when set, overrides the bind address (the existing
  MUSE_TETHER_PERMISSION_MODE env override is the precedent: env
  is the test surface, config files are the product surface). A
  config file alone can never widen the bind. The override's use
  is journaled. This is what lets the bench smoke test exercise
  the listener on 127.0.0.1.
- **Framing**: the same newline-delimited JSON-RPC as stdio, one
  request per line, responses through dispatch with origin
  "tailnet".
- **Pairing**: the first line on a connection must be
  `{"jsonrpc":"2.0","id":<any>,"method":"tether/auth","params":{"token":"<pairing token>"}}`.
  The token is compared in constant time against cfg's
  pairing_token. Success: a result `{"authenticated":true}` and
  the connection proceeds. Failure or any other first line: an
  error reply, the failure journaled (never the token, never the
  attempted value), and the connection dropped. Until auth, no
  dispatch happens.
- **Concurrency**: one thread, one client connection at a time
  (further connects wait in the listen backlog). The kill switch
  is honored through dispatch per line; the accept loop also
  checks it per connection and stops accepting while tether.stop
  exists.
- **Lifetime**: the listener lives alongside the stdio loop and
  dies with the process. machine_status gains the line
  `listener: <status>` (Crew T wires the call in tools.c via
  listener.h; when the listener was never started the line reads
  `listener: off`).

## 5. Area G: gates in the app (app/perms.c)

Crew G owns: app/perms.c, app/perms.h, tests/test_perms.c
(extended), docs/integration-g.md. The coordinator wires main.c
hooks (card rendering fields, rail/status listener line) from the
integration note.

- **Parsing**: perms_parse_line accepts both the legacy three-field
  line (origin stdio, class shell_exec, subject = the command) and
  the new four-field line. MtPermEntry gains `origin` and
  `tool_class` fields (class derived: shell_exec for legacy lines;
  for four-field lines, the subject's first token when it is one of
  the known gated tools, else shell_exec for stdio subjects with no
  known prefix, which is exactly the tailnet shell_exec case).
- **The card**: perms_format_prompt names the tool, its class, and
  the argument summary as recorded. For write_file the recorded
  subject already carries path and byte count; show them as such.
  For capture_screen the card states that a screenshot was
  requested and by which connection (the entry's origin). The
  recorded-form caveats (one line, 511 cap, probably truncated)
  carry over verbatim in spirit.
- **Allow-once**: the grant mechanics are unchanged (transient
  exact-subject line + companion file + sweep). What differs by
  origin:
  - stdio shell_exec: re-issue through the existing callback, as
    today.
  - anything else (new tool classes, and tailnet-origin calls):
    the app cannot re-issue what it did not originate (for
    write_file it never sees the content; for tailnet calls the
    caller is remote). Allow-once writes the transient grant,
    marks the entry resolved, and the card/journal say plainly:
    granted once; the caller may retry now. The transient line is
    removed on the existing sweep paths (next startup at the
    latest). perms needs a second begin-path for this
    (grant-without-reissue); the existing begin/finish pair for
    shell stays untouched.
  - grantability checks (perms_command_grantable) apply to
    subjects exactly as to commands: a subject that cannot be
    granted exactly is refused fail-closed with the reason on the
    card.
- **Allow-forever / deny**: unchanged mechanics; allow-forever's
  editable pattern defaults to the full subject (the owner may
  trim it to a prefix ending in `*`, e.g. `read_file D:\work*`).
- **Listener state in the app**: main.c's STATUS block gains a
  listener line, sourced from the machine_status result text (the
  `listener: ...` line of section 4) refreshed on Connect and when
  machine_status runs. perms exposes the parse helper
  (`perms_parse_listener_line`) as a pure function so it is
  natively tested; main.c renders what it returns. When no line is
  present (an older server), the status shows nothing about the
  listener rather than guessing.

## 6. Verification (bench)

tests/build-check.sh stays green at every integration and gains:

- tests/smoke.sh: tools/list now carries all nine tools.
- tests/smoke-tools.sh (Crew T): with file_root set to a temp tree
  and always-allow: list_dir lists, read_file reads, write_file
  writes and the content reads back. In ask-first: each new tool
  fails closed and its request is recorded with the right subject;
  a grant for the subject lets exactly that call through. Escape
  attempts refused in both modes: `../` above the root, an
  absolute path outside the roots, and (POSIX) a symlink inside
  the root pointing outside it. run_build: a configured build
  runs and returns its output; an unknown name fails naming the
  defined ones. capture_screen on the bench: the honest
  unavailable answer, and in ask-first it is refused by the gate
  before ever reaching the capture code.
- tests/smoke-listener.sh (Crew L): server started with listen=on,
  a token, and MUSE_TETHER_LISTEN_ADDR=127.0.0.1 on a test port.
  Wrong token: dropped, failure journaled, no dispatch. No auth
  line first: dropped. Right token: initialize answers,
  machine_status answers and reports the listener line, a gated
  shell_exec in ask-first is refused and recorded with origin
  tailnet. Kill switch: with tether.stop present, a dispatched
  call closes the connection unanswered, as on stdio.
- tests/test_perms.c gains the four-field parse, class derivation,
  capture_screen and write_file prompt text, and the listener-line
  parse, all counted in its total.

## 7. Area D: the client record (docs/TAILNET-CLIENT.md)

Docs only; no code, no join attempted. The document describes, from
the tailscale connector's own flow: how Elfie's bench joins JD's
tailnet (`/opt/hatch/bin/tailscale up` prints an approval link only
JD can approve, in his Tailscale admin; the bench device requests
the name `muse`; approval lasts per the link's terms and `down`
erases the bench's identity), how connections are then made (the
runtime proxy on port 3130 carries TCP to the workstation's
tailnet address; the first request to an address needs its own
approval), the pairing token's handling (generated in the
workstation's tether.conf; a secret that never enters chat, logs,
or any repository; it reaches Elfie's side only through a channel
JD chooses and is held in protected storage, presented only in the
tether/auth handshake), and the one step that needs JD's hand
(approving the bench node) called out as a separate scheduled step
taken with him present. The document also states what the bench
client is not: it accepts no inbound connections of its own and
hosts nothing.

## 8. Areas, ownership, integration order

| Area | Owns | Delivers |
| --- | --- | --- |
| Foundation (coordinator) | docs/PHASE2.md, server/core.c/h, server/dispatch.c/h, server/main.c, server/tools.h signature | Sections 2, landed on main first |
| T Tools | server/tools.c, server/filetools.c/h, server/screen.c/h, tests/smoke-tools.sh, docs/integration-t.md | Section 3 |
| L Listener | server/listener.c/h, tests/smoke-listener.sh, docs/integration-l.md | Section 4 |
| G Gates | app/perms.c/h, tests/test_perms.c, docs/integration-g.md | Section 5 |
| D Docs | docs/TAILNET-CLIENT.md | Section 7 |

Coordinator's pen also: build.bat, CMakeLists.txt,
tests/build-check.sh, tests/smoke.sh, app/main.c wiring, README.md,
BUILDING.md, and this document's landed-state annotation.

Integration order: foundation, then T, then L (main.c listener
wiring), then G (main.c card/status wiring), then D (docs, any
time). Build check and the smoke suites green after each
integration; main pushed after each. Branches: phase2/t, phase2/l,
phase2/g, phase2/d. No branch deletions, no force pushes.

### Landed state (December 13, 2026, first Phase 2 campaign)

- **Foundation: landed** on main (5d0ba1a) — this spec, dispatch
  extraction, generalized gate, confinement, config extension.
- **Area L (listener): landed and integrated** (branch phase2/l;
  main 21b0392 including the ws2_32/iphlpapi link wiring). Native
  and MinGW builds warning-clean; smoke-listener 21/24, with the
  3 open checks asserting Area T's tools.c wiring (machine_status
  listener line, four-field tailnet request line), expected green
  when T lands and the suite is re-run.
- **Area G (app gates): landed and integrated** (branch phase2/g;
  main 5a09eea including the coordinator's main.c wiring per
  docs/integration-g.md). Perms suite 139 checks, 0 failures;
  build check all green. One coordinator choice recorded: the
  listener line populates on the first machine_status run after
  Connect rather than an auto-run at Connect.
- **Area T (tool suite): INCOMPLETE.** The crew stopped at the
  execution-risk gate on its clone and declined the pre-relayed
  authorization, asking for JD's fresh plain-words go-ahead
  relayed as a new instruction. Nothing was written, committed,
  or pushed. list_dir/read_file/write_file/run_build/
  capture_screen do not exist yet; shell_exec still uses the
  legacy gate wrapper; tools/list still carries four tools.
- **Area D (client record): written, not committed.** The crew
  completed docs/TAILNET-CLIENT.md but declined to run git
  inside its clone after the same notice; the document is held
  outside the repo pending the same fresh go-ahead.

### Campaign closed (December 13, 2026, finisher crew)

JD was asked in plain words and answered fresh (6:13 PM EST:
"Yes, go ahead and finish the tool suite"). On that answer:

- **Area D: landed.** docs/TAILNET-CLIENT.md committed on
  branch phase2/d and merged to main, preserved as written,
  including its author's two flagged wording items.
- **Area T: landed and integrated** (branch phase2/t;
  docs/integration-t.md). filetools.c carries list_dir,
  read_file, write_file (confine, gate, act; temp-sibling write
  and rename) and run_build (config-named builds only); screen.c
  carries capture_screen (gate first; GDI + in-house PNG/base64
  on Windows; the honest unavailable answer with no desktop).
  tools/list carries all nine tools; shell_exec rides the
  generalized gate (four-field request lines, origin recorded);
  machine_status emits the `listener:` line.
- **Verification, pristine clone at the closing tip:** the full
  tests/build-check.sh is green, all steps: server native
  warning-clean; smoke 35/35; smoke-tools 28/28 (round trips,
  four escape forms refused, ask-first subjects recorded,
  grants exact); smoke-listener 25/25 (the 3 checks that waited
  on T now pass; one pre-T check's expectation was corrected to
  section 4's status semantics, "connected <peer>" during a live
  call, with the "listening" form asserted over stdio before any
  client connects); server and app cross-compile for Windows
  warning-clean; session 25, panels 31/0, perms 139/0,
  settings 103/0, voice 49/49.
- **Phase 2 is closed on the bench.** Everything in section 9
  still awaits JD's workstation; nothing there is claimed.

## 9. What awaits JD's workstation (expected, stated now)

The listener on the real tailnet (a 100.64/10 bind on the
workstation, the bench approved by JD and connected); a real
screenshot returned as image content; a real configured build run
end to end; the new gates surfacing live in the app for tailnet
calls; the MSVC build through build.bat with the new sources; the
Windows junction confinement case; and the bench-node approval
step itself, taken with JD at his admin console. None of that is
claimed by bench proof.
