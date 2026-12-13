/* test_perms.c - native bench tests for app/perms.c (Area E).
 *
 * Covers the three things docs/BUILD-OUT.md section 10 makes
 * load-bearing:
 *   1. the permission-requests.log parser, including a recorded
 *      command at the server's 511-character cap (probably
 *      truncated) and malformed lines;
 *   2. the transient-line sweep: an allow-once that dies mid-flow
 *      leaves one exact-match line, startup removes exactly that
 *      line, and a pre-existing identical permanent grant survives;
 *   3. the tether.conf mode writer: exactly ask-first /
 *      always-allow is written, other lines are preserved, and an
 *      invalid value writes nothing.
 * Plus deny (writes nothing to grants.txt, stops nagging across a
 * restart), allow-forever pattern validation, the kill switch file,
 * and the matcher edge cases perms_command_grantable refuses.
 *
 * The data directory is redirected with MUSE_TETHER_HOME (the
 * server core's own override) to a fresh temp directory.
 *
 * Build and run:
 *   gcc -std=c17 -Wall -Wextra -O2 -o build/test_perms \
 *       tests/test_perms.c app/perms.c server/core.c && ./build/test_perms
 */
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../app/perms.h"
#include "../server/core.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, name) do { \
    g_checks++; \
    if (cond) { printf("PASS: %s\n", name); } \
    else { printf("FAIL: %s (line %d)\n", name, __LINE__); g_failures++; } \
} while (0)

static char g_dir[512];

static void path_of(char *out, size_t out_len, const char *name) {
    snprintf(out, out_len, "%s/%s", g_dir, name);
}

static void write_text(const char *name, const char *text) {
    char p[640];
    path_of(p, sizeof p, name);
    FILE *f = fopen(p, "wb");
    if (!f) { perror("write_text"); exit(2); }
    fputs(text, f);
    fclose(f);
}

static char *read_text(const char *name) {
    char p[640];
    path_of(p, sizeof p, name);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    static char buf[65536];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static int file_exists(const char *name) {
    char p[640];
    path_of(p, sizeof p, name);
    FILE *f = fopen(p, "rb");
    if (f) { fclose(f); return 1; }
    return 0;
}

static int count_occurrences(const char *hay, const char *needle) {
    int count = 0;
    size_t nl = strlen(needle);
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) { count++; p += nl; }
    return count;
}

/* Fake re-issue: stands in for the server at permission-check time.
 * It asserts the transient grant is visible in grants.txt while the
 * call runs, exactly as the real server's grants_match would see
 * it, and records the command it was handed. */
static char g_reissued[PERMS_CMD_BUF];
static int g_grant_seen_during_call = 0;
static int fake_reissue(const char *command, void *ctx) {
    (void)ctx;
    snprintf(g_reissued, sizeof g_reissued, "%s", command);
    char *grants = read_text("grants.txt");
    g_grant_seen_during_call =
        grants && strstr(grants, command) != NULL;
    return 0;
}
static int failing_reissue(const char *command, void *ctx) {
    (void)command; (void)ctx;
    return -1; /* not connected / busy: the call never starts */
}

/* ---------- parser ---------- */

static void test_parser(void) {
    MtPermEntry e;
    CHECK(perms_parse_line("2026-12-13T10:00:00Z\tPENDING\tgit status\n", &e) == 1,
          "parser: well-formed line parses");
    CHECK(strcmp(e.timestamp, "2026-12-13T10:00:00Z") == 0,
          "parser: timestamp field");
    CHECK(strcmp(e.command, "git status") == 0, "parser: command field");
    CHECK(e.possibly_truncated == 0, "parser: short command not flagged");
    CHECK(strcmp(e.key, "2026-12-13T10:00:00Z\tPENDING\tgit status") == 0,
          "parser: key is the full line without newline");

    CHECK(perms_parse_line("2026-12-13T10:00:00Z\tPENDING\tgit status\r\n", &e) == 1 &&
          strcmp(e.command, "git status") == 0,
          "parser: CRLF line parses, command clean");

    /* A recorded command at the 511-char cap: build the exact line
     * the server writes for an over-long command. */
    char big[600];
    memset(big, 'x', 511);
    big[511] = '\0';
    char line[1200];
    snprintf(line, sizeof line, "2026-12-13T10:01:00Z\tPENDING\t%s\n", big);
    CHECK(perms_parse_line(line, &e) == 1, "parser: 511-char entry parses");
    CHECK(strlen(e.command) == 511, "parser: 511-char command kept whole");
    CHECK(e.possibly_truncated == 1,
          "parser: 511-char command flagged possibly truncated");

    char prompt[PERMS_PROMPT_BUF];
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "probably truncated") != NULL,
          "prompt: truncated entry says so plainly");
    CHECK(strstr(prompt, "as recorded") != NULL,
          "prompt: command presented as the recorded form");
    MtPermEntry small;
    perms_parse_line("2026-12-13T10:00:00Z\tPENDING\tgit status\n", &small);
    perms_format_prompt(&small, prompt, sizeof prompt);
    CHECK(strstr(prompt, "may not be the exact original") != NULL,
          "prompt: every entry carries the recorded-form caveat");
    CHECK(strstr(prompt, "probably truncated") == NULL,
          "prompt: short entry is not called truncated");

    CHECK(perms_parse_line("not a request line\n", &e) == 0,
          "parser: garbage rejected");
    CHECK(perms_parse_line("2026-12-13T10:00:00Z\tDONE\tgit status\n", &e) == 0,
          "parser: non-PENDING status rejected");
    CHECK(perms_parse_line("2026-12-13T10:00:00Z\tPENDING\t\n", &e) == 0,
          "parser: empty command rejected");
    CHECK(perms_parse_line("", &e) == 0, "parser: empty line rejected");
    CHECK(perms_parse_line(NULL, &e) == 0, "parser: NULL rejected");
}

/* ---------- matcher edge cases ---------- */

static void test_grantable(void) {
    char why[256];
    CHECK(perms_command_grantable("git status", NULL, 0) == 1,
          "grantable: ordinary command");
    CHECK(perms_command_grantable("# comment-like", why, sizeof why) == 0 &&
          strstr(why, "comment") != NULL,
          "grantable: leading '#' refused (grants comment)");
    CHECK(perms_command_grantable(" indented", NULL, 0) == 0,
          "grantable: leading space refused (matcher skips it)");
    CHECK(perms_command_grantable("dir *", why, sizeof why) == 0 &&
          strstr(why, "prefix") != NULL,
          "grantable: trailing '*' refused (would be a prefix grant)");
    CHECK(perms_pattern_valid("git status", NULL, 0) == 1,
          "pattern: exact command valid");
    CHECK(perms_pattern_valid("git *", NULL, 0) == 1,
          "pattern: trailing-* prefix form valid");
    CHECK(perms_pattern_valid("g*t status", NULL, 0) == 0,
          "pattern: interior '*' rejected");
    CHECK(perms_pattern_valid("git status\nrm x", NULL, 0) == 0,
          "pattern: newline rejected");
    CHECK(perms_pattern_valid("", NULL, 0) == 0,
          "pattern: empty rejected");
    CHECK(perms_pattern_valid("# note", NULL, 0) == 0,
          "pattern: leading '#' rejected");
}

/* ---------- poll, deny, persistence ---------- */

static void seed_requests(void) {
    write_text("permission-requests.log",
               "2026-12-13T10:00:00Z\tPENDING\tgit status\n"
               "2026-12-13T10:02:00Z\tPENDING\techo hello\n"
               "2026-12-13T10:03:00Z\tPENDING\tgit status\n");
    /* note: the third line is a distinct entry (later timestamp)
     * for the same command */
}

static void test_poll_and_deny(void) {
    seed_requests();
    CHECK(perms_init() == 1, "init: succeeds on a fresh data dir");
    CHECK(perms_poll() == 3, "poll: three new entries surface");
    CHECK(perms_pending_count() == 3, "poll: badge count is 3");
    CHECK(perms_poll() == 0, "poll: second poll adds nothing new");
    const MtPermEntry *first = perms_pending_at(0);
    CHECK(first && strcmp(first->command, "git status") == 0,
          "poll: entries in log order");
    CHECK(perms_pending_at(3) == NULL, "poll: out-of-range index is NULL");

    MtPermEntry denied = *perms_pending_at(1); /* echo hello */
    CHECK(perms_deny(&denied) == 1, "deny: succeeds");
    CHECK(!file_exists("grants.txt"),
          "deny: grants.txt was never created (nothing written)");
    CHECK(perms_pending_count() == 2, "deny: badge drops to 2");
    CHECK(file_exists("app.journal") &&
          strstr(read_text("app.journal"), "denied by the owner") != NULL,
          "deny: journaled in app.journal");

    /* Restart: the denied entry stays dismissed, the others return. */
    CHECK(perms_init() == 1, "init: restart");
    CHECK(perms_poll() == 2, "poll after restart: denied entry stays gone");
    CHECK(perms_pending_count() == 2, "poll after restart: badge is 2");
}

/* ---------- allow once: full flow, rollback, crash sweep ---------- */

static void test_allow_once(void) {
    /* Pre-existing permanent grant for the very command we will
     * allow once: the transient append/remove must not eat it. */
    write_text("grants.txt", "git status\npermanent other\n");
    perms_init();
    perms_poll();
    const MtPermEntry *e0 = perms_pending_at(0);
    CHECK(e0 && strcmp(e0->command, "git status") == 0,
          "allow-once: entry present");
    MtPermEntry entry = *e0;

    g_grant_seen_during_call = 0;
    CHECK(perms_allow_once_begin(&entry, fake_reissue, NULL) == 1,
          "allow-once: begin succeeds");
    CHECK(strcmp(g_reissued, "git status") == 0,
          "allow-once: re-issued command is the recorded command");
    CHECK(g_grant_seen_during_call == 1,
          "allow-once: grant visible while the call runs");
    CHECK(perms_allow_once_in_flight() == 1, "allow-once: in flight");
    char *grants = read_text("grants.txt");
    CHECK(count_occurrences(grants, "git status\n") == 2,
          "allow-once: transient line appended after the permanent one");
    CHECK(file_exists("grants-transient.txt"),
          "allow-once: companion file records the transient line");

    CHECK(perms_allow_once_finish(&entry) == 1,
          "allow-once: finish removes the transient line");
    grants = read_text("grants.txt");
    CHECK(count_occurrences(grants, "git status\n") == 1,
          "allow-once: permanent identical grant survives the removal");
    CHECK(strstr(grants, "permanent other\n") != NULL,
          "allow-once: other grants untouched");
    CHECK(!file_exists("grants-transient.txt"),
          "allow-once: companion file removed when empty");
    CHECK(perms_pending_count() == 1,
          "allow-once: entry resolved, badge drops");
    CHECK(strstr(read_text("app.journal"), "allow-once") != NULL,
          "allow-once: journaled in app.journal");
}

static void test_allow_once_rollback(void) {
    perms_init();
    perms_poll();
    const MtPermEntry *e0 = perms_pending_at(0);
    CHECK(e0 != NULL, "rollback: an entry is pending");
    if (!e0) return;
    MtPermEntry entry = *e0;
    char before[65536];
    snprintf(before, sizeof before, "%s",
             read_text("grants.txt") ? read_text("grants.txt") : "");
    CHECK(perms_allow_once_begin(&entry, failing_reissue, NULL) == 0,
          "rollback: begin fails when the re-issue cannot start");
    const char *after = read_text("grants.txt");
    CHECK(after && strcmp(after, before) == 0,
          "rollback: grants.txt is byte-identical after rollback");
    CHECK(!file_exists("grants-transient.txt"),
          "rollback: no companion file left behind");
    CHECK(perms_allow_once_in_flight() == 0, "rollback: not in flight");
}

static void test_crash_sweep(void) {
    /* Simulate dying mid-flow: begin (grant + companion written,
     * call in flight), then perms_init as a fresh process would. */
    perms_init();
    perms_poll();
    const MtPermEntry *e0 = perms_pending_at(0);
    CHECK(e0 != NULL, "sweep: an entry is pending");
    if (!e0) return;
    MtPermEntry entry = *e0;
    CHECK(perms_allow_once_begin(&entry, fake_reissue, NULL) == 1,
          "sweep: begin leaves the transient grant in place");
    /* no finish: the "process dies" here */
    CHECK(perms_init() == 1, "sweep: restart init succeeds");
    const char *grants = read_text("grants.txt");
    char needle[600];
    snprintf(needle, sizeof needle, "%s\n", entry.command);
    CHECK(grants && count_occurrences(grants, needle) == 1,
          "sweep: transient line swept; the permanent one remains");
    CHECK(!file_exists("grants-transient.txt"),
          "sweep: companion file removed by the sweep");
    CHECK(perms_allow_once_in_flight() == 0,
          "sweep: nothing in flight after restart");
    /* The swept entry was never resolved, so it surfaces again:
     * the request is still ungranted and still pending. */
    CHECK(perms_poll() >= 1, "sweep: unresolved entry resurfaces");
}

/* ---------- allow forever ---------- */

static void test_allow_forever(void) {
    perms_init();
    perms_poll();
    const MtPermEntry *e0 = perms_pending_at(0);
    CHECK(e0 != NULL, "forever: an entry is pending");
    if (!e0) return;
    MtPermEntry entry = *e0;
    int before_count = perms_pending_count();
    CHECK(perms_allow_forever(&entry, "bad * pattern * here") == 0,
          "forever: invalid pattern refused");
    CHECK(perms_allow_forever(&entry, entry.command) == 1,
          "forever: exact pattern written");
    const char *grants = read_text("grants.txt");
    char needle[600];
    snprintf(needle, sizeof needle, "%s\n", entry.command);
    CHECK(grants && strstr(grants, needle) != NULL,
          "forever: pattern is in grants.txt");
    CHECK(perms_pending_count() == before_count - 1,
          "forever: entry resolved");
    /* Permanent means permanent: a restart sweep must not touch it. */
    perms_init();
    grants = read_text("grants.txt");
    CHECK(grants && strstr(grants, needle) != NULL,
          "forever: grant survives the startup sweep");
}

/* ---------- mode writer ---------- */

static void test_mode_writer(void) {
    write_text("tether.conf",
               "# a comment the owner wrote\n"
               "permission_mode=ask-first\n"
               "some_other_key=keep me\n");
    char mode[32];
    CHECK(perms_get_mode(mode, sizeof mode) == 1 &&
          strcmp(mode, "ask-first") == 0,
          "mode: reads ask-first");
    CHECK(perms_set_mode("always-allow") == 1, "mode: write always-allow");
    const char *conf = read_text("tether.conf");
    CHECK(conf && strstr(conf, "permission_mode=always-allow\n") != NULL,
          "mode: file carries exactly always-allow");
    CHECK(conf && strstr(conf, "# a comment the owner wrote\n") != NULL,
          "mode: comments preserved");
    CHECK(conf && strstr(conf, "some_other_key=keep me\n") != NULL,
          "mode: unknown keys preserved");
    CHECK(conf && strstr(conf, "permission_mode=ask-first") == NULL,
          "mode: old value fully replaced");
    CHECK(perms_get_mode(mode, sizeof mode) == 1 &&
          strcmp(mode, "always-allow") == 0,
          "mode: reads back always-allow");

    char snapshot[65536];
    snprintf(snapshot, sizeof snapshot, "%s", read_text("tether.conf"));
    CHECK(perms_set_mode("sometimes") == 0,
          "mode: invalid value refused");
    CHECK(perms_set_mode("always-allow ") == 0,
          "mode: trailing-space value refused (server would ignore it)");
    CHECK(perms_set_mode("") == 0, "mode: empty value refused");
    CHECK(strcmp(read_text("tether.conf"), snapshot) == 0,
          "mode: refused writes leave tether.conf byte-identical");
    CHECK(strstr(read_text("app.journal"), "permission_mode written") != NULL,
          "mode: change journaled (never silent)");

    CHECK(perms_set_mode("ask-first") == 1, "mode: write back ask-first");
    CHECK(perms_get_mode(mode, sizeof mode) == 1 &&
          strcmp(mode, "ask-first") == 0, "mode: reads back ask-first");
}

static void test_mode_missing_file(void) {
    char p[640];
    path_of(p, sizeof p, "tether.conf");
    remove(p);
    char mode[32];
    CHECK(perms_get_mode(mode, sizeof mode) == 0 &&
          strcmp(mode, "ask-first") == 0,
          "mode: missing file defaults to ask-first (fail closed)");
    CHECK(perms_set_mode("always-allow") == 1,
          "mode: missing file is created");
    const char *conf = read_text("tether.conf");
    CHECK(conf && strstr(conf, "permission_mode=always-allow\n") != NULL,
          "mode: created file carries the exact line");
}

/* ---------- kill switch ---------- */

static void test_kill_switch(void) {
    CHECK(perms_engage_kill_switch() == 1, "kill: engage succeeds");
    CHECK(file_exists("tether.stop"), "kill: tether.stop exists");
    const char *stop = read_text("tether.stop");
    CHECK(stop && strstr(stop, "delete this file by hand") != NULL,
          "kill: stop file itself documents manual removal");
    CHECK(strstr(read_text("app.journal"), "kill switch engaged") != NULL,
          "kill: journaled");
    /* And the server's own check agrees the switch is engaged. */
    TetherConfig cfg;
    tether_config_load(&cfg);
    CHECK(tether_kill_switch_engaged(&cfg) == 1,
          "kill: server core sees the switch engaged");
}

int main(void) {
    char tmpl[] = "/tmp/test_perms_XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { perror("mkdtemp"); return 2; }
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    setenv("MUSE_TETHER_HOME", g_dir, 1);

    test_parser();
    test_grantable();
    test_poll_and_deny();
    test_allow_once();
    test_allow_once_rollback();
    test_crash_sweep();
    test_allow_forever();
    test_mode_writer();
    test_mode_missing_file();
    test_kill_switch();

    printf("---\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
