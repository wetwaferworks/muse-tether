# Muse Tether: Managed File Transfers (F-06)

Status: Phase 4, December 13, 2026. This document describes the
three transfer paths of feature-map row F-06
(docs/OPENBOT-FEATURE-MAP.md), what is implemented, what is
bench-verified, and what is not built. The ADAPT ruling for the
row: transfers are confined to the file roots on the receiving
side and gated on both sides; an unverified hash is a failed
transfer, never a warning that proceeds.

The campaign goal, in JD's framing: no longer should JD have to
download a deliverable out of a chat window. Elfie builds on the
workstation (or the bench) and the artifact simply arrives where
it belongs.

## The discipline shared by every path

- **Manifest.** Every transfer declares a manifest up front:
  destination path, total size in bytes, and the whole-file
  SHA-256. The receiving side verifies size and hash end to end
  before the file counts as arrived.
- **Chunks carry their own hashes.** Each chunk is sent with the
  SHA-256 of its raw bytes and is verified before it is written.
  A chunk that fails is rejected; nothing is written for it.
- **Whole or nothing.** Incoming bytes land in a temporary
  sibling file (`<destination>.tether-part`). The destination
  becomes visible only whole, by rename, after verification
  succeeds... the temp-sibling-and-rename discipline write_file
  already used, extended to transfers.
- **Named incomplete state.** A partial transfer is not a torn
  file and not a silent gap: it is a named state (`incomplete`,
  reported with chunk counts), resumable by a later begin under
  the same manifest, and removed only by an explicit abort act.
- **Confinement and gate.** The destination must lie inside one
  of the configured `file_root` entries (confinement refuses
  first, exactly as in docs/PHASE2.md section 3.1), and every
  transfer step passes the generalized permission gate under its
  own subject (see the integration note for the subject strings).
  In ask-first mode with no matching grant, every step fails
  closed and the request is recorded.
- **Journaling in summary form only.** The journal records tool
  name, canonical path, byte counts, chunk counts and indices,
  and hash prefixes. Chunk content is never journaled, never
  echoed in a result, never logged.
- **No delete operation.** The transfer suite adds exactly one
  removal: `transfer_abort` deletes the transfer's own partial
  sibling file, the explicit act the feature map calls for. It
  never touches the destination file, and there is still no
  general delete anywhere in the tool suite.

## F-06.1 MCP-native transfer (implemented, bench-verified)

The built-in path. `server/transfer.c` grows the byte-moving of
read_file/write_file into five MCP tools:

| Tool | Arguments | Effect |
| --- | --- | --- |
| `transfer_begin` | `path`, `size`, `sha256`, `chunk_size?` | Declares the manifest; creates (or resumes) the partial sibling; returns transfer id, chunk geometry, received count |
| `transfer_chunk` | `path`, `index`, `sha256`, `data` (base64) | Verifies the chunk's hash, writes it at its offset in the partial file |
| `transfer_finish` | `path` | Verifies size + whole-file SHA-256 against the manifest; on success renames the partial file over the destination |
| `transfer_abort` | `path` | Removes the incomplete state (partial sibling only) |
| `transfer_status` | `path` | Reports `none` / `incomplete` (with counts; also after a failed verification) / `complete` |

Facts of the implementation:

- Chunk size defaults to 65536 bytes and is clamped to
  1024..262144. One transfer is capped at 512 MiB and the server
  holds at most 8 open transfers.
- The transfer id is deterministic (derived from destination,
  manifest hash, and size), so a resumed transfer keeps its id.
- Resume: a `transfer_begin` whose manifest matches an existing
  partial file adopts it. Whole chunks already on disk count as
  received; a torn tail chunk does not and is resent. The
  whole-file hash at finish is the final guarantee regardless:
  any byte that is wrong, missing, or misplaced fails the
  transfer there.
- A finish whose hash or size disagrees with the manifest is a
  FAILED transfer: the destination is not created, the partial
  state stays `incomplete (verification failed)`, and the sender
  may resume (resending chunks) or abort. There is no code path
  in which an unverified file is renamed into place.
- SHA-256 is the in-house implementation in `server/sha256.c`
  (no external libraries, per the project's standing rule),
  verified against the FIPS 180-4 test vectors.
- Bench proof: `tests/test_transfer.c` (52 checks: round-trip of
  a 200,003-byte binary artifact sent out of order, corrupted
  chunk rejection, failed-verification finish, interruption and
  resume, confinement escapes, ask-first fail-closed on all five
  subjects, grants passing) and the wire-level smoke in
  `tests/smoke-transfer.sh`. Both run in `tests/build-check.sh`.

## F-06.2 Tailscale transfer (client implemented, bench-verified over loopback + a CONNECT proxy shape; the real tailnet is not yet exercised)

For artifacts too large or awkward for the MCP path, the same
transfer protocol rides a direct TCP connection between the
bench and the workstation:

- `client/tether-put.c` is a small pure-C bench-side client (its
  own build via `tests/build-check.sh`; it is NOT part of the
  Windows product build). Given `--host/--port/--token/--file/
  --dest`, it computes the manifest, performs the `tether/auth`
  pairing handshake, and drives transfer_begin / transfer_chunk /
  transfer_finish exactly as an MCP client would.
- With `--proxy <host:port>` it connects through an HTTP CONNECT
  proxy first. On the real path that proxy is the runtime proxy
  on port 3130 and the destination is the workstation's tailnet
  address (docs/TAILNET-CLIENT.md section 3, which fixes the
  address form and the approval behavior). The client code is
  identical either way; only the dial changes.
- The token is presented in exactly one place, the `tether/auth`
  handshake, and is never printed (docs/TAILNET-CLIENT.md
  section 4's handling rules apply unchanged).
- Bench proof: `tests/smoke-transfer.sh` runs the client against
  a locally run Tether server on loopback (the listener's
  `MUSE_TETHER_LISTEN_ADDR` test hook, as in
  tests/smoke-listener.sh), once directly and once through a
  local CONNECT proxy (tests/fake_connect_proxy.c) standing in
  for the runtime proxy. A 300,001-byte binary artifact arrived
  both ways with a matching SHA-256, and an ask-first server
  refused the transfer over the wire with the subject recorded
  under origin `tailnet`.
- **What is not proven:** the real tailnet. The bench is not
  joined to JD's tailnet; the join is a separate scheduled step
  taken with JD present (docs/TAILNET-CLIENT.md section 6), and
  the workstation's tailnet address is JD's to fill in there.
  Nothing in this section claims a tailnet connection has been
  made.

## F-06.3 SSH file transfer (documented option only; NOT implemented, and honestly constrained)

An SSH / SFTP path is a configured option beside the two paths
above, for a future setup in which moving files with the
workstation's own SSH tooling is wanted. It is designed here as
an option. No code in this repository implements it, and nothing
pretends the path exists today.

**The honest constraint, recorded, not assumed away:** the
bench's current workstation account (gitsync) is git-only; shell
and scp are refused server-side, so this path does NOT exist
today. It needs a workstation-side account and keys arrangement
that is JD's and Cortana's to set up: a separate, non-git-only
account (or an SFTP-only account) on the workstation, its own
key pair, and its own confined home or transfer directory. That
setup is a workstation item, taken with JD present.

Nothing here proposes weakening the git-only account; the git
path stays exactly as locked as it is. If the arrangement is
ever made, the transfer discipline of this document (manifest,
SHA-256 verified end to end, confinement to the transfer
directory, whole-or-nothing arrival) applies to it unchanged,
and this section gets rewritten with the setup as it actually
stands.
