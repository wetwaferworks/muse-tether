/* test_session.c - native unit test for the session store
 * (app/session.c, BUILD-OUT section 5). Bench tooling, not part of
 * the product. Build:
 *   gcc -std=c17 -Wall -Wextra -o build/test_session \
 *       tests/test_session.c app/session.c app/config.c \
 *       server/core.c server/json.c
 * The store runs against a fresh temp data directory pinned via
 * MUSE_TETHER_HOME (and the store's own test seam).
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/session.h"
#include "../app/config.h"

static int failures = 0;
static int checks = 0;

static void check(int cond, const char *what) {
    checks++;
    if (cond) {
        printf("PASS: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

int main(void) {
    char tmpl[] = "/tmp/mt-session-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { printf("FAIL: mkdtemp\n"); return 1; }
    setenv("MUSE_TETHER_HOME", dir, 1);
    mt_session_set_data_dir_for_test(dir);

    /* create */
    char id1[64] = "", id2[64] = "";
    check(mt_session_create(id1, sizeof id1) == 1, "create returns 1");
    check(strlen(id1) > 16 && strstr(id1, "-new-session") != NULL,
          "create id has timestamp-slug shape");
    char active[64] = "";
    check(mt_config_get("active_session", active, sizeof active) == 1 &&
              strcmp(active, id1) == 0,
          "create records active_session in config");

    /* empty load */
    MtSessionTurn *turns = NULL;
    int count = -1;
    check(mt_session_load(id1, &turns, &count) == 1 && count == 0,
          "empty session loads with count 0");
    mt_session_free(turns, count);

    /* append + round-trip, including JSON escapes */
    const char *tricky = "Hello \"world\"\nsecond line \\ tab\t end";
    check(mt_session_append(id1, "user", "You", tricky, "") == 1,
          "append user turn");
    check(mt_session_append(id1, "assistant", "Muse", "Reply text.", "") == 1,
          "append assistant turn");
    check(mt_session_append(id1, "user", "You", "Look at this", "img1.png") == 1,
          "append turn with image name");
    check(mt_session_append("../evil", "user", "You", "x", "") == 0,
          "append rejects a path-like id");
    check(mt_session_append(id1, NULL, NULL, NULL, NULL) == 1,
          "append tolerates NULL fields");

    turns = NULL; count = -1;
    check(mt_session_load(id1, &turns, &count) == 1 && count == 4,
          "load returns all appended turns");
    if (count == 4) {
        check(strcmp(turns[0].role, "user") == 0 &&
                  strcmp(turns[0].text, tricky) == 0,
              "escaped text round-trips exactly");
        check(strcmp(turns[1].role, "assistant") == 0 &&
                  strcmp(turns[1].text, "Reply text.") == 0,
              "assistant turn round-trips");
        check(strcmp(turns[2].image, "img1.png") == 0,
              "image name round-trips");
        check(turns[3].text && turns[3].text[0] == '\0',
              "NULL text loads as empty");
    }
    mt_session_free(turns, count);

    /* missing session */
    turns = NULL; count = -1;
    check(mt_session_load("19990101-000000-nope", &turns, &count) == 0,
          "load of a missing session returns 0");

    /* append creates a missing file */
    check(mt_session_append("20200102-030405-manual", "user", "You",
                            "seeded by append", "") == 1,
          "append creates a missing session file");

    /* list: newest first, titles and counts */
    check(mt_session_create(id2, sizeof id2) == 1, "second create");
    check(mt_session_append(id2, "user", "You",
                            "  A different first line\nmore", "") == 1,
          "append to second session");
    MtSessionInfo infos[8];
    int n = mt_session_list(infos, 8);
    check(n == 3, "list finds all three sessions");
    if (n == 3) {
        check(strcmp(infos[0].id, id2) == 0,
              "list is newest first");
        check(strcmp(infos[0].title, "A different first line") == 0,
              "title is the first user line, trimmed, first line only");
        check(infos[0].turns == 1, "turn count is reported");
        check(infos[0].updated[0] != '\0', "updated timestamp is reported");
        int found_manual = 0;
        for (int i = 0; i < n; i++)
            if (strcmp(infos[i].id, "20200102-030405-manual") == 0)
                found_manual = 1;
        check(found_manual, "append-created session is listed");
    }
    MtSessionInfo one[1];
    check(mt_session_list(one, 1) == 1, "list respects max");

    printf("---\n%s: %d checks, %d failure(s)\n",
           failures ? "TEST_SESSION FAILED" : "TEST_SESSION PASSED",
           checks, failures);
    return failures ? 1 : 0;
}
