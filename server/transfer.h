/* transfer.h - Muse Tether managed file transfers (Phase 4,
 * docs/OPENBOT-FEATURE-MAP.md row F-06.1, the MCP-native path).
 *
 * Five tools grow read_file/write_file's byte-moving into a real
 * transfer capability for build-sized artifacts:
 *
 *   transfer_begin   {path, size, sha256, chunk_size?}
 *   transfer_chunk   {path, index, sha256, data}   (data: base64)
 *   transfer_finish  {path}
 *   transfer_abort   {path}
 *   transfer_status  {path}
 *
 * Discipline (F-06 ADAPT ruling):
 * - confine first, gate second, then act, exactly as filetools.c;
 *   every tool has its own gate subject (see transfer.c).
 * - A manifest (destination path, total size, whole-file SHA-256)
 *   is declared at begin and verified end to end at finish. An
 *   unverified hash is a FAILED transfer, never a warning.
 * - Each chunk carries its own SHA-256 and is verified before it
 *   is written; a bad chunk is rejected and nothing is written.
 * - Bytes land in a temporary sibling (<path>.tether-part) and
 *   the destination becomes visible only whole, by rename, at a
 *   successful finish (the write_file discipline, extended).
 * - A partial transfer is a named incomplete state: it is
 *   reported by transfer_status, resumable by a later
 *   transfer_begin with the same manifest, and removed only by
 *   the explicit transfer_abort act.
 * - Journal summaries (set here, journaled by dispatch) carry
 *   counts, sizes, and hashes only. Chunk content is never
 *   journaled, never echoed.
 *
 * Wiring: this file deliberately does NOT edit server/tools.c.
 * tether_transfer_register() and TETHER_TRANSFER_TOOLS_JSON are
 * the registration surface; docs/integration-phase4-transfer.md
 * carries the exact tools.c snippet the coordinator applies. */
#ifndef MUSE_TETHER_TRANSFER_H
#define MUSE_TETHER_TRANSFER_H

#include "core.h"
#include "json.h"

/* Registration entry point for the coordinator's tools.c wiring.
 * Returns the number of transfer tools (5). Stateless: transfer
 * state is created lazily by transfer_begin. */
int tether_transfer_register(void);

/* The tools/list fragment for the five transfer tools: a JSON
 * array (same shape as TETHER_TOOLS_JSON) the coordinator merges
 * into the server's tool list. */
extern const char TETHER_TRANSFER_TOOLS_JSON[];

/* Run one transfer tool by name. Same contract as
 * tether_tool_call: 0 success, 1 error, -1 when the name is not a
 * transfer tool. summary receives the one-line journal summary
 * (counts, sizes, hashes; never content). */
int tether_transfer_tool_call(TetherConfig *cfg, const char *origin,
                              const char *name, const Json *args,
                              StrBuf *out,
                              char *summary, size_t summary_len);

/* Base64 (RFC 4648, padded), shared with the bench client.
 * Encode: out needs ((n+2)/3)*4+1 chars. Decode: returns the byte
 * count written to out, or -1 on malformed input / overflow. */
size_t tether_b64_encoded_len(size_t n);
void tether_b64_encode(const unsigned char *data, size_t n, char *out);
long tether_b64_decode(const char *text, unsigned char *out, size_t out_cap);

#endif /* MUSE_TETHER_TRANSFER_H */
