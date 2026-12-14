# Phase 4 Integration Note: The Operator Path

Step 5 of the Phase 4 sequence: the design note and bench client
capabilities, coordinated with Phase 3's bridge through the
docs. Authorization of record: JD, Sun Dec 13, 2026, 7:08 PM
EST: "Yes, go ahead with Phase 4."

## What the operator path is, after both phases landed

The operator (Elfie, on the bench) reaches the workstation
three ways, all over the tailnet, all under the server's
permission model:

1. **The Phase 3 bridge** (`bridge/`, tether-bridge): the bench
   chat endpoint. Its MCP client (`bridge/mcp_client.c`) holds
   the authenticated tailnet connection to the workstation's
   tether server, so the Muse JD chats with can call the
   server's tools in the same session. This is Phase 3's
   territory and Phase 4 did not touch it.
2. **The Phase 4 transfer client** (`client/tether-put.c`,
   F-06.2): the batch path for build-sized artifacts, speaking
   tether/auth plus the F-06.1 transfer protocol, directly or
   through the documented CONNECT proxy shape
   (docs/TAILNET-CLIENT.md section 3, docs/TRANSFER.md).
3. **The app itself**, locally: JD's window onto the same
   server, its prompt cards the gate's face for every origin,
   tailnet calls included.

## Coordination record (no collisions)

- Phase 4 grew the server's served tool list from 9 to 30
  during the campaign. Phase 3's bridge smoke initially
  asserted the Phase 2 nine exactly; their coordinator moved
  it to subset-based assertions (the nine required, growth
  permitted) and mirrored the new server sources into the
  bridge smoke's build list, on their own integration line
  (their commits 47803dc, b588fcb). The two campaigns met only
  in build lists and in `tests/build-check.sh`, and every
  meeting merged cleanly or by file-list union.
- Phase 4 never edited `bridge/`, `app/agent.*`,
  `app/remote.*`, `server/chatd*`, or `docs/CHAT-SPAN.md`.
  Phase 3 never edited the Phase 4 tool modules. The one
  shared routing point, `server/dispatch.c`'s tools/list
  splice, was extended by Phase 4 in append-only fashion.
- The bridge's MCP client needs no Phase 4 change to call the
  new tools: it dispatches by name against tools/list, and the
  new classes arrive with their gate subjects in their
  descriptions, so the bridge's operator meets the same
  ask-first refusals and grant shapes as any caller.

## What remains on this path (stated, not assumed)

- The live span itself: the bench joining JD's tailnet and the
  first authenticated session against the real workstation
  listener is a scheduled step taken with JD present
  (docs/TAILNET-CLIENT.md section 6). Nothing in either phase
  claims it has happened.
- F-06.3 (SSH/SFTP transfer) remains a documented option
  requiring a workstation-side account arrangement that is
  JD's and Cortana's to set up (docs/TRANSFER.md). The
  git-only gitsync account is untouched and unweakened.
- F-36 (remote access to the host) is carried by this span's
  existence: the listener, the gate, and the bridge are its
  mechanism. Its per-feature product questions (which client
  shapes JD blesses for daily use) belong to his code review.
