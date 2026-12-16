/* pairing.h - Muse Tether app: the short-code pairing model.
 *
 * The app side of the listener's tether/pair flow (server/
 * pairing.h). The server writes the pending request to
 * pairing-request.txt in the data directory; this module reads
 * it, formats the card the owner decides on, and writes the
 * decision to pairing-decision.txt. Approval state lives
 * server-side; this module is the card and the pen, exactly as
 * perms.c is for permission requests.
 *
 * The module is platform-neutral C (stdio only, plus the
 * server core's tether_data_dir / tether_now_utc / tether_oneline,
 * already linked into the app), so its parsing, card text, and
 * decision writes are natively unit-tested on the bench
 * (tests/test_pairing.c). It deliberately does NOT include
 * windows.h or tether.h.
 *
 * Files this module touches in the data directory:
 *   pairing-request.txt   read-only here (the server writes
 *                         and removes it)
 *   pairing-decision.txt  written here (decision + the code
 *                         the card displayed); the server
 *                         consumes and removes it
 *   app.journal           approvals and denials are journaled
 *                         with the "pairing" tag; the code and
 *                         any credential never appear in it
 *
 * Safety invariants: the decision is the owner's act in the
 * app, the only allow path; a request the server has expired
 * is never shown as decidable; the approve decision names the
 * exact code the card displayed, so a stale card cannot
 * approve a newer request (the server verifies the code's
 * hash and counts a mismatch toward its lockout).
 */
#ifndef MUSE_TETHER_APP_PAIRING_H
#define MUSE_TETHER_APP_PAIRING_H

#include <stddef.h>

#define MT_PAIR_PEER_BUF 64
#define MT_PAIR_CLIENT_BUF 64
#define MT_PAIR_CODE_BUF 8 /* six digits + NUL, with slack */
#define MT_PAIR_TS_BUF 32
#define MT_PAIR_KEY_BUF (MT_PAIR_TS_BUF + MT_PAIR_PEER_BUF + \
                         MT_PAIR_CODE_BUF + 2)
/* Buffer main.c should hand pairing_format_card. */
#define MT_PAIR_CARD_BUF 1024

typedef struct {
    char peer[MT_PAIR_PEER_BUF];     /* the requesting address */
    char client[MT_PAIR_CLIENT_BUF]; /* its label, may be "" */
    char code[MT_PAIR_CODE_BUF];     /* the six digits */
    char requested[MT_PAIR_TS_BUF];  /* UTC, as recorded */
    long long expires_epoch;         /* the request's deadline */
    char key[MT_PAIR_KEY_BUF];       /* identity: requested,
                                        peer, and code joined */
} MtPairRequest;

/* ---------- parsing and card text (pure; natively tested) -- */

/* Parse pairing-request.txt content (key=value lines: peer,
 * client, requested, expires, code). Returns 1 and fills *out
 * for a well-formed record: a peer line, a code of exactly six
 * digits, and a numeric expiry. Anything else returns 0. */
int pairing_parse_request(const char *text, MtPairRequest *out);

/* Build the card text for a request into out: what is asking,
 * the code in full, what approving does, and when the request
 * expires. Plain words; the code is the only secret-shaped
 * thing in it, and it is the owner's own screen it appears on. */
void pairing_format_card(const MtPairRequest *req,
                         char *out, size_t out_len);

/* ---------- lifecycle and polling ---------- */

/* Re-read pairing-request.txt. Returns 1 when a NEW request
 * (one whose key differs from the last seen) is now pending,
 * 0 otherwise, including when the file is missing or the
 * record is unreadable. Call on Connect and on the poll
 * timer, as with perms_poll. */
int pairing_poll(void);

/* The pending request, or NULL when none is pending or the
 * pending one has passed its expiry (an expired request is
 * never decidable, whatever the file still says; the server
 * removes it on its own side). The pointer is invalidated by
 * the next pairing_poll / action call; copy it before acting. */
const MtPairRequest *pairing_current(void);

/* Approve the pending request: write pairing-decision.txt
 * naming the decision and the exact code the card displayed,
 * and journal the approval (peer only; never the code).
 * Returns 1 when the decision was written. With no live
 * request pending, writes nothing and returns 0. */
int pairing_approve(void);

/* Deny the pending request: write the denial and journal it.
 * Returns 1 when the decision was written. */
int pairing_deny(void);

/* Full path of a file in the data directory (for status
 * messages), as perms_data_path. */
void pairing_data_path(char *out, size_t out_len, const char *name);

#endif /* MUSE_TETHER_APP_PAIRING_H */
