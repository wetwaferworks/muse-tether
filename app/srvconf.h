/* srvconf.h - Muse Tether app: the server-setup model. This
 * module is the app's pen for the SERVER SETUP keys of
 * tether.conf (pairing_token, listen, listen_port, file_root):
 * the keys the in-app setup surface in Settings reads and
 * writes so the owner never has to edit the file by hand
 * (docs/PHASE2.md section 2.3 names the keys; JD's setup
 * doctrine, 2026-12-14: everything is set up inside the app,
 * then Connect).
 *
 * Division of pens, deliberate:
 *  - app/perms.c owns exactly one tether.conf key,
 *    permission_mode, through its confirmed mode switch.
 *  - app/settings.c (the settings model) never writes
 *    tether.conf; the Settings VIEW's Server setup section
 *    calls this module.
 *  - The server (server/core.c) is the only reader that
 *    matters: every write here is in the server's own
 *    key=value format, and the round trip is tested against
 *    the server's real loader (tether_config_load).
 *
 * Invariants:
 *  - The pairing token's VALUE is never read by this module.
 *    The reader reports presence only; the value crosses the
 *    module only in the write paths (mint / replace) and in
 *    the mint's show-once out buffer. It is never journaled,
 *    never logged, never echoed: the journal records the fact
 *    of a write, never the value.
 *  - Writers preserve every other line of tether.conf
 *    verbatim (comments and unknown keys included), replace
 *    the first occurrence of a key they own, and drop later
 *    duplicates of it, exactly as perms_set_mode does for
 *    permission_mode. A missing file is created from the
 *    server's own starter text (server/core.c) with the
 *    change applied.
 *  - Nothing here broadens access silently: writing
 *    listen=on still leaves the listener gated by the
 *    pairing token (the server refuses to listen without
 *    one) and by the permission model on every call.
 *
 * The module is platform-neutral stdio/string code (plus the
 * server core's tether_data_dir / tether_now_utc /
 * tether_oneline, already linked into the app) with one
 * platform seam: the CSPRNG behind the token mint. It is
 * natively unit-tested on the bench (tests/test_srvconf.c).
 */
#ifndef MUSE_TETHER_SRVCONF_H
#define MUSE_TETHER_SRVCONF_H

#include <stddef.h>

#define SRVCONF_PATH_MAX 1024
#define SRVCONF_MAX_ROOTS 8
/* The server copies the token into a TETHER_TOKEN_MAX (128)
 * buffer, so a usable token is at most 127 characters. */
#define SRVCONF_TOKEN_MAX 127
/* A minted token is 128 bits, hex-encoded: 32 characters. */
#define SRVCONF_TOKEN_HEX_LEN 32

/* The server-setup state as the Settings surface shows it.
 * token_set is presence only: the value is not in this struct
 * and no function in this module returns it. listen_port is
 * the configured port (TETHER_DEFAULT_LISTEN_PORT, 8737,
 * when the key is absent), listen_enabled the configured
 * listen value (0 when absent: the server's default). The
 * file roots are the raw configured values; the server
 * canonicalizes them at load and drops any it cannot
 * resolve, so a root listed here confers access only when
 * the server's loader keeps it (the round-trip tests prove
 * the two agree on real directories). */
typedef struct {
    int token_set;
    int listen_enabled;
    int listen_port;
    char file_roots[SRVCONF_MAX_ROOTS][SRVCONF_PATH_MAX];
    int file_root_count;
} MtSrvConf;

/* Read the server-setup keys from a tether.conf at an
 * explicit path (the testable core) or from the server's
 * data directory. Parsing mirrors server/core.c exactly:
 * key=value, the value's leading spaces/tabs skipped, CR/LF
 * stripped, scalar keys last-wins, file_root accumulating
 * up to SRVCONF_MAX_ROOTS. A missing file reads as the
 * defaults (no token, listen off, port 8737, no roots).
 * Always returns 1 and fills *out. Read-only: neither
 * function creates or writes a file. */
int srvconf_read_from(const char *conf_path, MtSrvConf *out);
int srvconf_read(MtSrvConf *out);

/* 1 when value is a usable pairing token after trimming
 * surrounding whitespace: 1..SRVCONF_TOKEN_MAX characters,
 * none of them whitespace or control characters (the server
 * reads the token as one line's whole value, and its own
 * starter text says "no spaces in it"). */
int srvconf_token_valid(const char *value);

/* Write pairing_token to a tether.conf at an explicit path
 * (the testable core) or in the server's data directory.
 * The value is trimmed and validated (srvconf_token_valid);
 * an invalid value writes nothing and returns 0. On success
 * the file's first pairing_token line is replaced (later
 * duplicates dropped), or the line is appended when none
 * exists; every other line is preserved verbatim. The
 * data-directory form also journals the fact of the write
 * in app.journal (never the value). Returns 1 on success. */
int srvconf_write_token_from(const char *conf_path, const char *token);
int srvconf_write_token(const char *token);

/* Mint a fresh token: 128 bits from the OS CSPRNG
 * (BCryptGenRandom on Windows, /dev/urandom on the bench),
 * hex-encoded (SRVCONF_TOKEN_HEX_LEN characters), written
 * through srvconf_write_token. On success the hex is also
 * copied to out_hex (needs SRVCONF_TOKEN_HEX_LEN + 1 bytes)
 * so the view can show it once; returns 1. On any failure
 * nothing is written and 0 is returned. The _in form takes
 * the data directory explicitly. */
int srvconf_mint_token_in(const char *data_dir,
                          char *out_hex, size_t out_len);
int srvconf_mint_token(char *out_hex, size_t out_len);

/* Write listen and listen_port. enabled is taken as a
 * boolean; port must be 1..65535 (an invalid port writes
 * nothing and returns 0). Same replace/drop-duplicates/
 * preserve discipline as the token writer. The
 * data-directory form journals the written values (the
 * listen state and port are not secrets). */
int srvconf_write_listen_from(const char *conf_path,
                              int enabled, int port);
int srvconf_write_listen(int enabled, int port);

/* Replace the whole file_root set (0..SRVCONF_MAX_ROOTS
 * roots). Each root must be non-empty, shorter than
 * SRVCONF_PATH_MAX, and free of control characters (a
 * newline in a root would corrupt the file); any violation
 * writes nothing and returns 0. The new set is emitted
 * where the first old file_root line stood (later old
 * lines dropped), or appended when the file had none;
 * every other line is preserved verbatim. An empty set
 * removes every file_root line, which the server reads as
 * "the file tools refuse every call" (fail closed). The
 * data-directory form journals the root count. */
int srvconf_write_roots_from(const char *conf_path,
                             const char *const *roots, int count);
int srvconf_write_roots(const char *const *roots, int count);

#endif /* MUSE_TETHER_SRVCONF_H */
