/* pairing.c - see pairing.h. Platform specifics sit behind
 * #ifdef _WIN32, as in core.c: the CSPRNG is CryptGenRandom
 * (advapi32, which every server link line already carries) on
 * Windows and /dev/urandom elsewhere. */
#include "pairing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sha256.h"

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#else
#include <unistd.h>
#endif

/* ---------- pending state (the listener serves one client
 * at a time, so one pending pairing is the whole state) --- */

static int g_active = 0;
static char g_code_hash[65] = ""; /* SHA-256 hex of the code */
static char g_peer[64] = "";
static long long g_expires = 0;   /* epoch seconds */
static int g_attempts = 0;

/* ---------- CSPRNG (the srvconf mint's seam, server side) - */

static int pairing_random_bytes(unsigned char *buf, size_t len) {
    if (!buf || len == 0) return 0;
#ifdef _WIN32
    HCRYPTPROV prov = 0;
    if (!CryptAcquireContextA(&prov, NULL, NULL, PROV_RSA_FULL,
                              CRYPT_VERIFYCONTEXT))
        return 0;
    BOOL ok = CryptGenRandom(prov, (DWORD)len, buf);
    CryptReleaseContext(prov, 0);
    return ok != 0;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return 0;
    size_t got = fread(buf, 1, len, f);
    fclose(f);
    return got == len;
#endif
}

/* Six digits, each drawn from the CSPRNG with rejection of
 * bytes >= 250 so every digit is equally likely. */
static int generate_code(char *out, size_t out_len) {
    if (!out || out_len < TETHER_PAIR_CODE_LEN + 1) return 0;
    int i = 0;
    while (i < TETHER_PAIR_CODE_LEN) {
        unsigned char b = 0;
        if (!pairing_random_bytes(&b, 1)) return 0;
        if (b >= 250) continue;
        out[i++] = (char)('0' + (b % 10));
    }
    out[TETHER_PAIR_CODE_LEN] = '\0';
    return 1;
}

/* Constant-time equality, the listener's token_equal shape. */
static int hash_equal(const char *a, const char *b) {
    size_t alen = a ? strlen(a) : 0;
    size_t blen = b ? strlen(b) : 0;
    size_t n = alen > blen ? alen : blen;
    unsigned int diff = (alen != blen) ? 1u : 0u;
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char x = alen ? (unsigned char)a[i % alen] : 0;
        unsigned char y = blen ? (unsigned char)b[i % blen] : 0;
        diff |= (unsigned int)(x ^ y);
    }
    return diff == 0 && blen > 0;
}

static int ttl_seconds(void) {
    const char *env = getenv("MUSE_TETHER_PAIR_TTL_SECONDS");
    if (env && *env) {
        int v = atoi(env);
        if (v >= 10 && v <= 3600) return v;
    }
    return TETHER_PAIR_DEFAULT_TTL_SECONDS;
}

static void remove_quiet(const char *path) {
    if (path && *path) remove(path);
}

static void clear_files(const TetherConfig *cfg) {
    remove_quiet(cfg->pairing_request_path);
    remove_quiet(cfg->pairing_decision_path);
}

static void end_request(void) {
    g_active = 0;
    g_code_hash[0] = '\0';
    g_peer[0] = '\0';
    g_expires = 0;
    g_attempts = 0;
}

/* Read one key=value text file's value for key into out.
 * Returns 1 when the key was present. The decision and request
 * files are this module's own small format: one key=value per
 * line, CR/LF stripped, no quoting. */
static int read_key_file(const char *path, const char *key,
                         char *out, size_t out_len) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[512];
    int found = 0;
    size_t klen = strlen(key);
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, key, klen) == 0 && line[klen] == '=') {
            const char *val = line + klen + 1;
            size_t n = strlen(val);
            if (n >= out_len) n = out_len - 1;
            memcpy(out, val, n);
            out[n] = '\0';
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

/* ---------- lifecycle ---------- */

void tether_pairing_init(const TetherConfig *cfg) {
    end_request();
    clear_files(cfg);
}

int tether_pairing_pending(void) {
    return g_active;
}

int tether_pairing_begin(const TetherConfig *cfg, const char *peer,
                         const char *client_label,
                         char *code_out, size_t code_out_len,
                         int *ttl_out) {
    if (g_active) return 0;
    char code[TETHER_PAIR_CODE_LEN + 1];
    if (!generate_code(code, sizeof code)) return 0;

    int ttl = ttl_seconds();
    long long now = (long long)time(NULL);

    /* The record the app reads: peer, label, the code (shown
     * on the card), and the expiry. The code's plaintext lives
     * only here and on the client's screen, both on the
     * owner's own machines, until the request ends. */
    FILE *f = fopen(cfg->pairing_request_path, "w");
    if (!f) return 0;
    char now_iso[32];
    tether_now_utc(now_iso, sizeof now_iso);
    fprintf(f, "peer=%s\n", peer ? peer : "");
    fprintf(f, "client=%s\n", client_label ? client_label : "");
    fprintf(f, "requested=%s\n", now_iso);
    fprintf(f, "expires=%lld\n", now + ttl);
    fprintf(f, "code=%s\n", code);
    fclose(f);

    tether_sha256_hex(code, strlen(code), g_code_hash);
    snprintf(g_peer, sizeof g_peer, "%s", peer ? peer : "");
    g_expires = now + ttl;
    g_attempts = 0;
    g_active = 1;

    if (code_out && code_out_len >= sizeof code)
        memcpy(code_out, code, sizeof code);
    if (ttl_out) *ttl_out = ttl;

    char summary[160];
    if (client_label && *client_label) {
        char one[80];
        tether_oneline(one, sizeof one, client_label, sizeof one - 1);
        snprintf(summary, sizeof summary, "%s (%s)",
                 g_peer, one);
    } else {
        snprintf(summary, sizeof summary, "%s", g_peer);
    }
    tether_journal(cfg, "listener", "pair requested", summary);
    return 1;
}

TetherPairOutcome tether_pairing_poll(const TetherConfig *cfg) {
    if (!g_active) return TETHER_PAIR_WAIT;

    /* A decision file is the app's answer. It is consumed
     * (removed) on every read, decided or not. */
    char decision[32] = "";
    int have_decision =
        read_key_file(cfg->pairing_decision_path, "decision",
                      decision, sizeof decision);
    if (have_decision) {
        char presented[64] = "";
        read_key_file(cfg->pairing_decision_path, "code",
                      presented, sizeof presented);
        remove_quiet(cfg->pairing_decision_path);
        if (strcmp(decision, "deny") == 0) {
            /* A denial needs no code: refusing can never widen
             * access, so it is honored as written. */
            tether_journal(cfg, "listener", "pair denied", g_peer);
            clear_files(cfg);
            end_request();
            return TETHER_PAIR_DENIED;
        }
        if (strcmp(decision, "approve") == 0) {
            char presented_hash[65];
            tether_sha256_hex(presented, strlen(presented),
                              presented_hash);
            if (hash_equal(presented_hash, g_code_hash)) {
                clear_files(cfg);
                end_request();
                return TETHER_PAIR_APPROVED;
            }
            /* The approval named a code that is not the one
             * this request issued (a stale card, or a guess).
             * Counted, journaled without the value, and the
             * request lives on until the lockout or the TTL. */
            g_attempts++;
            char note[96];
            snprintf(note, sizeof note, "attempt %d of %d from %s",
                     g_attempts, TETHER_PAIR_MAX_ATTEMPTS, g_peer);
            tether_journal(cfg, "listener", "pair code mismatch",
                           note);
            if (g_attempts >= TETHER_PAIR_MAX_ATTEMPTS) {
                tether_journal(cfg, "listener", "pair locked out",
                               g_peer);
                clear_files(cfg);
                end_request();
                return TETHER_PAIR_LOCKED_OUT;
            }
            return TETHER_PAIR_WAIT;
        }
        /* An unrecognized decision is not an approval. */
        tether_journal(cfg, "listener", "pair decision unreadable",
                       g_peer);
        return TETHER_PAIR_WAIT;
    }

    if ((long long)time(NULL) > g_expires) {
        tether_journal(cfg, "listener", "pair expired", g_peer);
        clear_files(cfg);
        end_request();
        return TETHER_PAIR_EXPIRED;
    }
    return TETHER_PAIR_WAIT;
}

void tether_pairing_cancel(const TetherConfig *cfg, const char *reason) {
    if (!g_active) return;
    char note[160];
    snprintf(note, sizeof note, "%s: %s",
             reason ? reason : "cancelled", g_peer);
    tether_journal(cfg, "listener", "pair cancelled", note);
    clear_files(cfg);
    end_request();
}

/* ---------- paired credentials ---------- */

int tether_pairing_mint_credential(const TetherConfig *cfg,
                                   const char *peer,
                                   char *out_hex, size_t out_len) {
    if (!out_hex || out_len < 33) return 0;
    unsigned char raw[16];
    if (!pairing_random_bytes(raw, sizeof raw)) return 0;
    char hex[33];
    tether_hex_encode(raw, sizeof raw, hex);

    char hash[65];
    tether_sha256_hex(hex, strlen(hex), hash);
    FILE *f = fopen(cfg->paired_clients_path, "a");
    if (!f) return 0;
    char now[32];
    tether_now_utc(now, sizeof now);
    fprintf(f, "%s\t%s\t%s\n", hash, now, peer ? peer : "");
    fclose(f);

    memcpy(out_hex, hex, sizeof hex);
    return 1;
}

int tether_pairing_credential_accepted(const TetherConfig *cfg,
                                       const char *token) {
    if (!token || !*token) return 0;
    char presented[65];
    tether_sha256_hex(token, strlen(token), presented);
    FILE *f = fopen(cfg->paired_clients_path, "r");
    if (!f) return 0;
    char line[512];
    int accepted = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (tab) *tab = '\0';
        if (hash_equal(presented, line)) accepted = 1;
        /* No early exit: the work done does not depend on
         * which line matched. */
    }
    fclose(f);
    return accepted;
}
