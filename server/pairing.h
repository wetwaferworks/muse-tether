/* pairing.h - Muse Tether server: short-code pairing for the
 * tailnet listener (the pairing-ease crew's feature).
 *
 * The flow, in one paragraph: a client whose first line on a
 * fresh connection is a tether/pair request (instead of the
 * tether/auth token handshake) starts a pairing. The server
 * generates a six-digit code from the OS CSPRNG, keeps only its
 * SHA-256 hash in memory, and writes a pending-pairing record
 * (pairing-request.txt in the data directory) carrying the
 * code, the requesting peer's address, and the expiry. The
 * code also travels to the client as a tether/pair/code
 * notification, so the client can show it. The owner compares
 * the code on the client's screen with the card the app shows
 * and approves (or denies) in the app; the app writes its
 * decision, with the code it displayed, to pairing-decision.txt.
 * The listener polls for that decision on the held connection:
 * an approval whose code hashes to the stored hash mints a
 * long-lived credential (128 bits, the srvconf mint's shape)
 * and delivers it over the same connection; the server stores
 * only the credential's SHA-256 in paired-clients.txt, and a
 * later tether/auth presenting that credential is accepted
 * alongside the configured pairing_token.
 *
 * Fail closed everywhere: denial, expiry (five minutes by
 * default), three code mismatches (lockout), a disconnect, or
 * the kill switch all end the request with nothing granted.
 * Neither the code nor any credential is ever journaled,
 * logged, or written anywhere but the two places the design
 * names: the code lives in pairing-request.txt (the machine's
 * own data directory, beside tether.conf) until the request
 * ends, and the credential crosses the wire once, to the
 * client that asked for it. The journal records the path taken
 * (short-code vs the configured token), the peer, and the
 * outcome, never a value.
 *
 * The TTL is five minutes; the MUSE_TETHER_PAIR_TTL_SECONDS
 * environment variable overrides it (10..3600 seconds) as a
 * test hook, in the spirit of MUSE_TETHER_PERMISSION_MODE.
 */
#ifndef MUSE_TETHER_PAIRING_H
#define MUSE_TETHER_PAIRING_H

#include "core.h"

typedef enum {
    TETHER_PAIR_WAIT = 0,   /* no decision yet; keep waiting */
    TETHER_PAIR_APPROVED,   /* approved, code verified */
    TETHER_PAIR_DENIED,     /* denied in the app */
    TETHER_PAIR_EXPIRED,    /* the TTL ran out */
    TETHER_PAIR_LOCKED_OUT  /* three mismatched decisions */
} TetherPairOutcome;

#define TETHER_PAIR_CODE_LEN 6
#define TETHER_PAIR_MAX_ATTEMPTS 3
#define TETHER_PAIR_DEFAULT_TTL_SECONDS 300

/* Remove any request/decision files a previous run left
 * behind (a pairing never survives a server restart: the held
 * connection it belonged to is gone). Call at listener start. */
void tether_pairing_init(const TetherConfig *cfg);

/* Begin a pairing for peer (client_label may be NULL). On
 * success the six digits (plus NUL) are in code_out and the
 * TTL seconds in *ttl_out; the caller hands the code to the
 * client as a notification. Only the code's hash is kept.
 * Journals the request (peer and label, never the code).
 * Returns 1 on success, 0 when a pairing is already pending
 * or the record could not be written. */
int tether_pairing_begin(const TetherConfig *cfg, const char *peer,
                         const char *client_label,
                         char *code_out, size_t code_out_len,
                         int *ttl_out);

/* Poll the pending pairing: consumes pairing-decision.txt
 * when the app has written one and checks the expiry. A
 * mismatched approval code is journaled and counted toward
 * the lockout; terminal outcomes remove the request and
 * decision files. Returns TETHER_PAIR_WAIT when nothing has
 * been decided yet (or no pairing is pending). */
TetherPairOutcome tether_pairing_poll(const TetherConfig *cfg);

/* Abandon the pending pairing without a decision (the client
 * disconnected, the kill switch engaged): removes the files
 * and journals the reason. No-op when nothing is pending. */
void tether_pairing_cancel(const TetherConfig *cfg, const char *reason);

/* 1 while a pairing is pending. */
int tether_pairing_pending(void);

/* Mint a paired credential: 128 bits from the OS CSPRNG,
 * hex-encoded to 32 characters (the srvconf mint's shape).
 * Appends one line to paired-clients.txt holding the
 * credential's SHA-256, the timestamp, and the peer; the
 * credential value itself is copied to out_hex (needs 33
 * bytes) for delivery to the client and is stored nowhere
 * else on this machine. Returns 1 on success. */
int tether_pairing_mint_credential(const TetherConfig *cfg,
                                   const char *peer,
                                   char *out_hex, size_t out_len);

/* 1 when the SHA-256 of token matches a credential recorded
 * in paired-clients.txt. The comparison of each stored hash
 * is constant-time; a missing file accepts nothing. */
int tether_pairing_credential_accepted(const TetherConfig *cfg,
                                       const char *token);

#endif /* MUSE_TETHER_PAIRING_H */
