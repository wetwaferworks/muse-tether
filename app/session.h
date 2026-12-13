/* session.h - persistent conversation sessions (BUILD-OUT section 5).
 *
 * One file per session in <data dir>/sessions/, named
 * <yyyymmdd-hhmmss>-<slug>.jsonl, one JSON object per line:
 *   {"ts":"...","role":"user|assistant|tether|tool","label":"...",
 *    "text":"...","image":"<file name or empty>"}
 * The active session id is kept in tether-app.conf (active_session)
 * through app/config.h; nobody else parses that file.
 *
 * This store is platform-neutral C (stdio/stdlib plus the C time
 * API and the thinnest possible directory glue) so it is natively
 * unit-tested on the bench (tests/test_session.c). The data
 * directory resolves exactly like server/core.c's tether_data_dir:
 * $MUSE_TETHER_HOME, else %LOCALAPPDATA%\MuseTether on Windows,
 * else $HOME/.muse-tether. A test (or embedder) may pin the
 * directory with mt_session_set_data_dir_for_test().
 */
#ifndef MUSE_TETHER_SESSION_H
#define MUSE_TETHER_SESSION_H

#include <stddef.h>

typedef struct {
    char id[64];        /* file base name without .jsonl */
    char title[96];     /* first user line, trimmed, or "New session" */
    char updated[32];   /* ISO UTC of last turn */
    int  turns;
} MtSessionInfo;

/* List sessions, newest first. Returns count (<= max). */
int  mt_session_list(MtSessionInfo *out, int max);
/* Create a new empty session; writes its id into out_id. Also
 * records the id as active_session in the app config.
 * Returns 1 on success, 0 on failure. */
int  mt_session_create(char *out_id, size_t out_len);
/* Load all turns of a session into memory (caller frees with
 * mt_session_free). Roles and kinds match the file format.
 * Returns 1 on success (an empty session loads as count 0),
 * 0 when the session file does not exist or cannot be read. */
typedef struct {
    char role[16]; char label[64]; char *text; char image[128];
} MtSessionTurn;
int  mt_session_load(const char *id, MtSessionTurn **out, int *count);
void mt_session_free(MtSessionTurn *turns, int count);
/* Append one turn to a session file (created when missing).
 * NULL label/text/image are treated as empty. Returns 1 on
 * success, 0 on failure (including an invalid id). */
int  mt_session_append(const char *id, const char *role,
                       const char *label, const char *text,
                       const char *image);

/* Test seam: pin the data directory (NULL clears the override).
 * Production code never calls this. */
void mt_session_set_data_dir_for_test(const char *dir);

#endif /* MUSE_TETHER_SESSION_H */
