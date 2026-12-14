# Phase 4 Integration Note: File Transfer (F-06)

Crew: Phase 4 FILE TRANSFER crew (map row F-06). Branch:
`phase4/transfer`. Charter exclusions honored: `server/tools.c`,
`server/tools.h`, `app/`, `docs/CHAT-SPAN.md` untouched; Phase 3
territory untouched. Authorization of record: JD, Sun Dec 13,
2026, 7:08 PM EST: "Yes, go ahead with Phase 4."

## What landed

- `server/sha256.h` / `server/sha256.c`: in-house SHA-256
  (FIPS 180-4), streaming API + hex helpers. No external
  libraries. Verified against the FIPS vectors (empty string,
  "abc", and the million-'a' streamed case) on the bench.
- `server/transfer.h` / `server/transfer.c`: the F-06.1 tools
  (transfer_begin, transfer_chunk, transfer_finish,
  transfer_abort, transfer_status), the registration surface
  (`tether_transfer_register()`, `TETHER_TRANSFER_TOOLS_JSON`,
  `tether_transfer_tool_call()`), and base64 helpers shared by
  the tools.
- `client/tether-put.c`: the F-06.2 bench client (see
  docs/TRANSFER.md). NOT part of the Windows product build.
- `docs/TRANSFER.md`: all three F-06 paths, with F-06.3 as a
  documented option and its honest constraint stated in
  substance (the gitsync account is git-only; shell/scp refused
  server-side; a separate workstation-side account/keys
  arrangement is JD's and Cortana's to set up; nothing weakens
  the git-only account). No code pretends F-06.3 exists.
- Tests: `tests/test_transfer.c`, `tests/smoke-transfer.sh`,
  `tests/transfer_harness.c`, `tests/fake_connect_proxy.c`, all
  wired into `tests/build-check.sh`.
- Build lists: `server/transfer.c` and `server/sha256.c` added
  to the server lists in `tests/build-check.sh` (native +
  Windows cross), `build.bat`, and `CMakeLists.txt`. Until the
  wiring below lands, the product server binary links the
  transfer objects but exposes no transfer tools (tools.c is the
  routing point); that is deliberate, not an oversight.

## Design decisions (the short list)

- Tool names are the charter's working set, kept:
  transfer_begin / transfer_chunk / transfer_finish /
  transfer_abort, plus transfer_status (needed to make the
  "named incomplete state" observable; the map requires the
  state to be named, and a state nobody can query is not named
  in any useful sense).
- Chunks are addressed by destination `path` (confined per call,
  like every file tool) rather than by transfer id alone; the id
  is returned by begin/status for correlation and is
  deterministic over (canonical path, manifest hash, size).
- Chunk carriage is base64 in the JSON `data` field: JSON-RPC
  lines are text, and read_file's precedent is that binary does
  not travel as raw text. Default chunk 65536 raw bytes.
- Per-chunk SHA-256 verified BEFORE the write; the whole-file
  SHA-256 verified at finish. A failed finish renames nothing.
- Resume trusts whole on-disk chunks (a torn tail chunk is
  resent); the finish hash is the guarantee underneath resume,
  so a wrong resume can only fail a transfer, never corrupt one.
- transfer_abort is the suite's only removal and removes only
  the transfer's own `.tether-part` sibling. The destination is
  never touched by abort. This is the "explicit act" of F-06.1.

## Gate subjects (new; grants.txt patterns match these)

| Tool | Subject |
| --- | --- |
| transfer_begin | `transfer_begin <canonical path> (<size> bytes)` |
| transfer_chunk | `transfer_chunk <canonical path> chunk <index>` |
| transfer_finish | `transfer_finish <canonical path>` |
| transfer_abort | `transfer_abort <canonical path>` |
| transfer_status | `transfer_status <canonical path>` |

One grant of `transfer_*` covers a whole transfer;
`transfer_chunk <path>*` covers every chunk of one destination.
Journal summaries carry the same counts/sizes/hash-prefixes and
never content; dispatch journals transfer calls like every other
tool once wired.

Limits: 512 MiB per transfer, 8 concurrent open transfers,
chunk size clamped to 1024..262144.

## The tools.c wiring snippet (coordinator applies at integration)

In `server/tools.c`:

1. Add the include with the others:

```c
#include "transfer.h"
```

2. Merge the tool list: change the tail of `TETHER_TOOLS_JSON`
   so the capture_screen object is followed by the transfer
   fragment. Concretely, replace the final

```c
    "{\"name\":\"capture_screen\","
    ...
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}"
    "]";
```

   ending with a version that splices the fragment in. The
   fragment `TETHER_TRANSFER_TOOLS_JSON` is a complete JSON array
   string; the clean way is to build the served list at startup
   instead of splicing literals: if the coordinator prefers the
   minimal diff, append the five tool objects from
   `TETHER_TRANSFER_TOOLS_JSON` (strip its outer `[` and `]`,
   prefix with a comma) before the closing `"]"`. Either way the
   result must parse as one array of 14 tool objects; the
   transfer fragment alone parses as an array of 5 (asserted in
   tests/test_transfer.c), and `tether_transfer_register()`
   returns 5 for a startup sanity check if wanted.

3. Route the calls: in `tether_tool_call`, immediately before
   the final `return -1;`, add:

```c
    {
        int trc = tether_transfer_tool_call(cfg, origin, name, args,
                                            text_out, summary,
                                            summary_len);
        if (trc != -1) return trc;
    }
```

   That is the whole wiring: confine/gate/journal behavior is
   inside transfer.c and dispatch.c already, in the same shapes
   filetools.c uses.

## Bench results (this branch, this bench)

- `tests/test_transfer.c`: 52 checks, 0 failures. Covers
  multi-chunk binary round-trip (200,003 bytes, out-of-order
  chunks, NUL bytes), corrupted-chunk rejection (nothing
  written, rejection journaled in summary form), wrong-manifest
  finish FAILED with no destination created and the state kept
  as named incomplete, interruption (1 chunk) + resume under the
  same manifest, `../` and absolute confinement refusals,
  ask-first fail-closed on all five subjects with subjects
  recorded, `transfer_*` grant passing, abort removing only the
  partial state.
- `tests/smoke-transfer.sh`: all checks passed. The harness
  server (real listener.c + dispatch.c + core.c gate/journal;
  its `tether_tool_call` is the delegation of step 3 above and
  nothing else) ran on loopback through the listener's
  `MUSE_TETHER_LISTEN_ADDR` hook. The client moved a 300,001
  byte binary artifact (5 chunks) directly over TCP and again
  through an HTTP CONNECT proxy (tests/fake_connect_proxy.c);
  both arrivals matched the artifact's SHA-256; the journal
  carried chunk summaries (counts, sizes, hash prefixes) and no
  content; an ask-first harness refused transfer_begin over the
  wire and recorded the subject with origin `tailnet`.
- `tests/build-check.sh` on this branch: see the crew's final
  report for the full-run result (run after this note was
  written; the transfer sections were green individually first).
- Windows cross-compile of transfer.c + sha256.c under the
  bench MinGW (win32 flavor): warning-clean. The full server
  cross-compile including them runs inside build-check.sh.

## Proven / not proven (kept distinct, per the charter)

- Proven on the bench: the F-06.1 tool semantics end to end at
  the tool layer; the F-06.2 protocol over a real TCP path and
  over a real TCP path through a CONNECT proxy shape; the gate,
  confinement, journaling, and auth behavior on that path (real
  listener and dispatch code).
- Not proven: the product server binary serving transfer tools
  (needs the wiring above, coordinator's step); the real
  tailnet (bench not joined; JD's scheduled step,
  docs/TAILNET-CLIENT.md section 6); anything on the
  workstation.

## Workstation list (JD / Cortana, at the desk)

1. After integration, build with build.bat and run a first real
   transfer bench-to-workstation once the tailnet join step
   (TAILNET-CLIENT.md section 6) has been taken: fill in the
   workstation tailnet address there, set `pairing_token` in
   the workstation's tether.conf, add grants for the transfer
   subjects JD wants standing, and put one build artifact with
   `client/tether-put --proxy <runtime proxy>:3130`.
2. F-06.3 only if wanted: create the separate workstation-side
   account/keys arrangement described in docs/TRANSFER.md.
   Nothing on the bench can or should do this, and the
   git-only gitsync account stays exactly as locked as it is.
3. Windows junction confinement case from docs/PHASE2.md
   section 2.5 applies to transfer destinations exactly as to
   the other file tools; worth one manual check with a junction
   inside a root pointing outside it.
