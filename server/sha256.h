/* sha256.h - SHA-256 (FIPS 180-4), written in-house for Muse
 * Tether. The project uses no external libraries beyond the C
 * standard library and OS APIs, so the transfer manifest hash
 * (docs/OPENBOT-FEATURE-MAP.md row F-06) needs its own small
 * implementation. Streaming API plus hex helpers. */
#ifndef MUSE_TETHER_SHA256_H
#define MUSE_TETHER_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t total_len;
    unsigned char block[64];
    size_t block_len;
} TetherSha256;

void tether_sha256_init(TetherSha256 *ctx);
void tether_sha256_update(TetherSha256 *ctx, const void *data, size_t len);
/* Writes 32 raw digest bytes to out. */
void tether_sha256_final(TetherSha256 *ctx, unsigned char out[32]);

/* One-shot: hex digest (64 chars + NUL) of a memory buffer. */
void tether_sha256_hex(const void *data, size_t len, char out_hex[65]);

/* Lowercase hex encoding of n bytes (out needs 2*n+1 chars). */
void tether_hex_encode(const unsigned char *bytes, size_t n, char *out);

#endif /* MUSE_TETHER_SHA256_H */
