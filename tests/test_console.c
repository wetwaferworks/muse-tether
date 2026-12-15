/* test_console.c - bench unit test for the Operator's Toolkit
 * console area (persistent shell sessions + background jobs).
 *
 * Exercises everything the bench honestly can:
 *  - the output ring: order, wrap, overflow dropping the oldest
 *    bytes with exact dropped accounting (nothing silent)
 *  - session/job id parsing (well-formed is a narrow shape)
 *  - the tools fragment parses and registers nine tools
 *  - ask-first: every subject fails closed and is recorded with
 *    the house subjects (shell_write and job_start carry the
 *    command text itself, as shell_exec does); a malformed id
 *    is refused before the gate and records nothing; a cwd
 *    outside the file roots is a confinement refusal, also
 *    before the gate
 *  - the kill switch: a console call that observes tether.stop
 *    terminates everything and refuses
 *  - on POSIX (the bench), the full living-process flows
 *    through the tool layer in always-allow: a session that
 *    remembers its directory and environment across calls, an
 *    exited session that still drains, origin ownership, jobs
 *    that run/poll/collect with real exit codes, job_kill, the
 *    session cap, idle expiry, stop_all, and the dropped-output
 *    marker on a >256 KiB flood
 *
 * The Windows process layer is cross-compiled by the build
 * check but cannot execute on the bench; its live proof awaits
 * the workstation, and nothing here pretends otherwise. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

#include "../server/console.h"
#include "../server/core.h"
#include "../server/json.h"

static int g_fail = 0, g_pass = 0;
static void check(int cond, const char *label) {
    if (cond) { g_pass++; printf("PASS: %s\n", label); }
    else { g_fail++; printf("FAIL: %s\n", label); }
}
static int contains(const char *hay, const char *needle) {
    return hay && needle && strstr(hay, needle) != NULL;
}
static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static char g_home[400];
static char g_root[512];
static char g_requests[600];

static void make_cfg(TetherConfig *cfg, PermissionMode mode) {
    memset(cfg, 0, sizeof *cfg);
    cfg->permission_mode = mode;
    snprintf(cfg->journal_path, sizeof cfg->journal_path,
             "%s/journal.log", g_home);
    snprintf(cfg->requests_path, sizeof cfg->requests_path,
             "%s", g_requests);
    snprintf(cfg->grants_path, sizeof cfg->grants_path,
             "%s/grants.txt", g_home);
    snprintf(cfg->stop_path, sizeof cfg->stop_path,
             "%s/tether.stop", g_home);
    snprintf(cfg->file_roots[0], sizeof cfg->file_roots[0],
             "%s", g_root);
    cfg->file_root_count = 1;
}

/* Run one console tool; returns the tool's rc and leaves the
 * output in out (caller frees). */
static int call(TetherConfig *cfg, const char *origin, const char *name,
                const char *args_json, char **out_text,
                char *summary, size_t summary_len) {
    char err[128];
    Json *args = args_json ? json_parse(args_json, err, sizeof err) : NULL;
    StrBuf out;
    sb_init(&out);
    int rc = tether_console_tool_call(cfg, origin, name, args, &out,
                                      summary, summary_len);
    *out_text = out.buf ? out.buf : strdup("");
    json_free(args);
    return rc;
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return strdup("");
    static char buf[16384];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static void test_ring(void) {
    TetherConsoleRing ring;
    tether_console_ring_init(&ring, 16);
    check(ring.cap == 16, "ring: capacity honored");
    tether_console_ring_push(&ring, "abcdefghij", 10);
    check(ring.len == 10 && ring.dropped_total == 0,
          "ring: push under cap drops nothing");
    char dst[32];
    size_t n = tether_console_ring_drain(&ring, dst, 4);
    check(n == 4 && memcmp(dst, "abcd", 4) == 0 && ring.len == 6,
          "ring: drain returns the oldest bytes in order");
    tether_console_ring_push(&ring, "klmnopqrstuv", 12);
    check(ring.len == 16 && ring.dropped_total == 2,
          "ring: overflow drops the oldest bytes and counts them");
    check(tether_console_ring_take_dropped(&ring) == 2 &&
          tether_console_ring_take_dropped(&ring) == 0,
          "ring: dropped-pending is reported exactly once");
    n = tether_console_ring_drain(&ring, dst, sizeof dst);
    check(n == 16 && memcmp(dst, "ghijklmnopqrstuv", 16) == 0,
          "ring: after a drop the ring holds the newest bytes");
    tether_console_ring_push(&ring, "0123456789ABCDEFGHIJ", 20);
    check(ring.len == 16 && ring.dropped_total == 6,
          "ring: an oversize chunk keeps its tail, counts the rest");
    n = tether_console_ring_drain(&ring, dst, sizeof dst);
    check(n == 16 && memcmp(dst, "456789ABCDEFGHIJ", 16) == 0,
          "ring: oversize chunk tail is the right bytes");
    tether_console_ring_free(&ring);
    check(ring.data == NULL && ring.cap == 0, "ring: free resets");
}

static void test_ids(void) {
    int is_job = -1;
    long num = -1;
    check(tether_console_parse_id("s1", &is_job, &num) &&
          is_job == 0 && num == 1, "id: s1 is session 1");
    check(tether_console_parse_id("j12", &is_job, &num) &&
          is_job == 1 && num == 12, "id: j12 is job 12");
    check(!tether_console_parse_id("s0", &is_job, &num), "id: s0 refused");
    check(!tether_console_parse_id("s01", &is_job, &num),
          "id: leading zero refused");
    check(!tether_console_parse_id("s", &is_job, &num), "id: bare s refused");
    check(!tether_console_parse_id("x1", &is_job, &num), "id: x1 refused");
    check(!tether_console_parse_id("s1x", &is_job, &num),
          "id: trailing junk refused");
    check(!tether_console_parse_id("s1234567890", &is_job, &num),
          "id: ten digits refused");
    check(!tether_console_parse_id("", &is_job, &num), "id: empty refused");
    check(!tether_console_parse_id(NULL, &is_job, &num), "id: NULL refused");
}

static void test_fragment(void) {
    check(tether_console_register() == 9, "console registers nine tools");
    char err[128];
    Json *frag = json_parse(TETHER_CONSOLE_TOOLS_JSON, err, sizeof err);
    check(frag && frag->type == JSON_ARRAY && frag->count == 9,
          "console fragment parses as a nine-tool array");
    json_free(frag);
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    char *out = NULL;
    char summary[192];
    int rc = call(&cfg, "stdio", "not_a_console_tool", "{}", &out,
                  summary, sizeof summary);
    check(rc == -1, "unknown tool name returns -1");
    free(out);
}

static void test_ask_first(void) {
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ASK_FIRST);
    char *out = NULL;
    char summary[256];

    int rc = call(&cfg, "stdio", "shell_open", "{}", &out,
                  summary, sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: shell_open refused");
    check(contains(read_all(g_requests), "shell_open"),
          "ask-first: shell_open subject recorded");
    free(out);

    rc = call(&cfg, "stdio", "job_start", "{\"command\":\"echo hi\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: job_start refused");
    check(contains(read_all(g_requests), "echo hi"),
          "ask-first: job_start subject is the command itself");
    free(out);

    rc = call(&cfg, "stdio", "shell_write",
              "{\"session\":\"s1\",\"text\":\"echo the-line\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: shell_write refused");
    check(contains(read_all(g_requests), "echo the-line"),
          "ask-first: shell_write subject is the text itself");
    check(contains(summary, "echo the-line"),
          "ask-first: shell_write summary carries the line");
    free(out);

    /* Malformed id: refused before the gate, nothing recorded. */
    char before[16384];
    snprintf(before, sizeof before, "%s", read_all(g_requests));
    rc = call(&cfg, "stdio", "shell_read", "{\"session\":\"banana\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "not a well-formed"),
          "ask-first: malformed session id refused plainly");
    check(strcmp(before, read_all(g_requests)) == 0,
          "ask-first: malformed id recorded nothing");
    free(out);

    /* Confinement: also before the gate. */
    rc = call(&cfg, "stdio", "shell_open", "{\"cwd\":\"/etc\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "outside the configured file roots"),
          "ask-first: cwd outside the roots is a confinement refusal");
    check(strcmp(before, read_all(g_requests)) == 0,
          "ask-first: confinement refusal recorded nothing");
    free(out);

    /* Wrong-kind id: refused before the gate too. */
    rc = call(&cfg, "stdio", "job_status", "{\"job\":\"s1\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "is a session id"),
          "ask-first: a session id at job_status refused plainly");
    check(strcmp(before, read_all(g_requests)) == 0,
          "ask-first: wrong-kind id recorded nothing");
    free(out);
}

static void test_kill_switch(void) {
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    FILE *f = fopen(cfg.stop_path, "w");
    check(f != NULL, "kill switch: stop file created");
    if (f) fclose(f);
    char *out = NULL;
    char summary[192];
    int rc = call(&cfg, "stdio", "shell_sessions", "{}", &out,
                  summary, sizeof summary);
    check(rc == 1 && contains(out, "kill switch"),
          "kill switch: a console call refuses and says why");
    free(out);
    remove(cfg.stop_path);
}

#ifndef _WIN32
/* Repeatedly call a drain tool, accumulating its text, until
 * the needle appears or the tries run out. Returns the
 * accumulated text (static buffer). */
static const char *drain_until(TetherConfig *cfg, const char *tool,
                               const char *key, const char *id,
                               const char *needle, int tries) {
    static char acc[1 << 20];
    acc[0] = '\0';
    char args[128];
    snprintf(args, sizeof args, "{\"%s\":\"%s\"}", key, id);
    for (int i = 0; i < tries; i++) {
        char *out = NULL;
        char summary[192];
        call(cfg, "stdio", tool, args, &out, summary, sizeof summary);
        size_t used = strlen(acc), add = strlen(out);
        if (used + add < sizeof acc - 1) memcpy(acc + used, out, add + 1);
        free(out);
        if (contains(acc, needle)) break;
        sleep_ms(50);
    }
    return acc;
}

static void test_flows(void) {
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    char *out = NULL;
    char summary[256];
    char args[1200];

    tether_console_reset_state();

    /* --- a session remembers its directory and environment --- */
    snprintf(args, sizeof args, "{\"cwd\":\"%s\"}", g_root);
    int rc = call(&cfg, "stdio", "shell_open", args, &out,
                  summary, sizeof summary);
    check(rc == 0 && contains(out, "session: s1"),
          "flow: shell_open returns session s1");
    free(out);

    rc = call(&cfg, "stdio", "shell_write",
              "{\"session\":\"s1\",\"text\":\"echo console-marker-42\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "sent"), "flow: shell_write accepted");
    free(out);
    const char *got = drain_until(&cfg, "shell_read", "session", "s1",
                                  "console-marker-42", 20);
    check(contains(got, "console-marker-42") &&
          contains(got, "state: running"),
          "flow: shell_read returns the command's output");

    call(&cfg, "stdio", "shell_write",
         "{\"session\":\"s1\",\"text\":\"cd sub\"}",
         &out, summary, sizeof summary);
    free(out);
    call(&cfg, "stdio", "shell_write",
         "{\"session\":\"s1\",\"text\":\"pwd\"}",
         &out, summary, sizeof summary);
    free(out);
    char needle[600];
    snprintf(needle, sizeof needle, "%s/sub", g_root);
    got = drain_until(&cfg, "shell_read", "session", "s1", needle, 20);
    check(contains(got, needle),
          "flow: the session's directory persists across calls");

    call(&cfg, "stdio", "shell_write",
         "{\"session\":\"s1\",\"text\":\"TETHER_MARK=xyzzy\"}",
         &out, summary, sizeof summary);
    free(out);
    call(&cfg, "stdio", "shell_write",
         "{\"session\":\"s1\",\"text\":\"echo val=$TETHER_MARK\"}",
         &out, summary, sizeof summary);
    free(out);
    got = drain_until(&cfg, "shell_read", "session", "s1", "val=xyzzy", 20);
    check(contains(got, "val=xyzzy"),
          "flow: the session's environment persists across calls");

    /* --- ownership: another origin can see, not touch --- */
    rc = call(&cfg, "tailnet", "shell_read", "{\"session\":\"s1\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "belongs to connection origin"),
          "flow: another origin cannot read the session");
    free(out);
    rc = call(&cfg, "tailnet", "shell_write",
              "{\"session\":\"s1\",\"text\":\"echo nope\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "belongs to connection origin"),
          "flow: another origin cannot write the session");
    free(out);
    rc = call(&cfg, "tailnet", "shell_sessions", "{}", &out,
              summary, sizeof summary);
    check(rc == 0 && contains(out, "s1") && contains(out, "origin: stdio"),
          "flow: shell_sessions lists the session with its origin");
    free(out);

    /* --- exit: still drains, refuses more input, closes --- */
    call(&cfg, "stdio", "shell_write",
         "{\"session\":\"s1\",\"text\":\"exit\"}",
         &out, summary, sizeof summary);
    free(out);
    got = drain_until(&cfg, "shell_read", "session", "s1",
                      "state: exited", 30);
    check(contains(got, "state: exited") && contains(got, "exit_code: 0"),
          "flow: an exited session reports its exit code");
    rc = call(&cfg, "stdio", "shell_write",
              "{\"session\":\"s1\",\"text\":\"echo late\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "has exited"),
          "flow: writing to an exited session is refused plainly");
    free(out);
    rc = call(&cfg, "stdio", "shell_close", "{\"session\":\"s1\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "had already exited"),
          "flow: closing an exited session says so");
    free(out);
    rc = call(&cfg, "stdio", "shell_read", "{\"session\":\"s1\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "no live session"),
          "flow: a closed session is gone");
    free(out);

    /* --- jobs: start, poll, collect, real exit codes --- */
    rc = call(&cfg, "stdio", "job_start",
              "{\"command\":\"echo job-marker-7\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "job: j1") &&
          contains(out, "state: running"),
          "flow: job_start returns job j1 running");
    free(out);
    got = drain_until(&cfg, "job_status", "job", "j1", "state: exited", 60);
    check(contains(got, "exit_code: 0"),
          "flow: the job exits with code 0");
    rc = call(&cfg, "stdio", "job_output", "{\"job\":\"j1\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "job-marker-7"),
          "flow: job_output collects the job's output");
    free(out);

    call(&cfg, "stdio", "job_start", "{\"command\":\"exit 3\"}",
         &out, summary, sizeof summary);
    free(out);
    got = drain_until(&cfg, "job_status", "job", "j2", "state: exited", 60);
    check(contains(got, "exit_code: 3"),
          "flow: a job's real exit code is reported (3)");

    call(&cfg, "stdio", "job_start", "{\"command\":\"sleep 30\"}",
         &out, summary, sizeof summary);
    free(out);
    rc = call(&cfg, "stdio", "job_kill", "{\"job\":\"j3\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "terminated"),
          "flow: job_kill terminates a running job");
    free(out);
    got = drain_until(&cfg, "job_status", "job", "j3", "state: exited", 30);
    check(contains(got, "state: exited"),
          "flow: a killed job reads as exited");
    rc = call(&cfg, "stdio", "job_kill", "{\"job\":\"j3\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "had already exited"),
          "flow: killing an exited job says so, successfully");
    free(out);

    /* Ownership applies to jobs too. */
    rc = call(&cfg, "tailnet", "job_output", "{\"job\":\"j1\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "belongs to connection origin"),
          "flow: another origin cannot collect a job's output");
    free(out);

    /* Wrong-kind ids are refused before anything else. */
    rc = call(&cfg, "stdio", "shell_read", "{\"session\":\"j1\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "is a job id"),
          "flow: a job id at shell_read is refused plainly");
    free(out);

    /* --- the session cap --- */
    tether_console_reset_state();
    int opened = 0;
    for (int i = 0; i < TETHER_CONSOLE_MAX_SESSIONS; i++) {
        rc = call(&cfg, "stdio", "shell_open", "{}", &out,
                  summary, sizeof summary);
        if (rc == 0) opened++;
        free(out);
    }
    check(opened == TETHER_CONSOLE_MAX_SESSIONS,
          "flow: sessions open up to the cap");
    rc = call(&cfg, "stdio", "shell_open", "{}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "already live"),
          "flow: one session past the cap is refused plainly");
    free(out);
    tether_console_stop_all();
    rc = call(&cfg, "stdio", "shell_sessions", "{}", &out,
              summary, sizeof summary);
    check(rc == 0 && contains(out, "count: 0"),
          "flow: stop_all leaves no sessions behind");
    free(out);

    /* --- idle expiry --- */
    tether_console_reset_state();
    tether_console_set_idle_timeout_ms(120);
    call(&cfg, "stdio", "shell_open", "{}", &out, summary, sizeof summary);
    free(out);
    sleep_ms(300);
    rc = call(&cfg, "stdio", "shell_sessions", "{}", &out,
              summary, sizeof summary);
    check(rc == 0 && contains(out, "count: 0"),
          "flow: an idle session expires and frees its slot");
    free(out);
    tether_console_set_idle_timeout_ms(0);

    /* --- the flood: drops are marked, never silent --- */
    tether_console_reset_state();
    call(&cfg, "stdio", "shell_open", "{}", &out, summary, sizeof summary);
    free(out);
    call(&cfg, "stdio", "shell_write",
         "{\"session\":\"s1\",\"text\":\"yes x | head -c 300000\"}",
         &out, summary, sizeof summary);
    free(out);
    int saw_drop = 0;
    for (int i = 0; i < 40 && !saw_drop; i++) {
        rc = call(&cfg, "stdio", "shell_read", "{\"session\":\"s1\"}",
                  &out, summary, sizeof summary);
        if (contains(out, "were dropped")) saw_drop = 1;
        free(out);
        sleep_ms(25);
    }
    check(saw_drop,
          "flow: a >256 KiB flood reports its dropped bytes in a marker");
    tether_console_stop_all();
}

/* Regressions from the Dec 14 server review of this file. Each
 * one was proven against the pre-fix code before it was fixed:
 * a killed job reported exit_code 1 (a placeholder, not the
 * status it died with), a shell_write to a session whose
 * foreground program never reads stdin blocked the server
 * forever, and spawned children inherited the server's open
 * files. */
static void test_review_regressions(void) {
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    char *out = NULL;
    char summary[192];
    int rc;

    /* A killed job reports the status it actually died with:
     * SIGKILL is 128 + 9 = 137, the convention proc_poll_exit
     * uses for every other signal death. */
    tether_console_reset_state();
    call(&cfg, "stdio", "job_start", "{\"command\":\"sleep 30\"}",
         &out, summary, sizeof summary);
    free(out);
    sleep_ms(200);
    rc = call(&cfg, "stdio", "job_kill", "{\"job\":\"j1\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "exit_code: 137"),
          "review: job_kill reports the SIGKILL status (137)");
    free(out);
    rc = call(&cfg, "stdio", "job_status", "{\"job\":\"j1\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "exit_code: 137"),
          "review: the killed job's recorded exit code is 137");
    free(out);

    /* A write to a session whose foreground program never reads
     * stdin is refused once the pipe fills and the write
     * deadline passes; it must never park the caller. (Against
     * the pre-fix code this test hangs: the sixth maximum-size
     * write never returned.) */
    tether_console_reset_state();
    call(&cfg, "stdio", "shell_open", "{}", &out, summary, sizeof summary);
    free(out);
    call(&cfg, "stdio", "shell_write",
         "{\"session\":\"s1\",\"text\":\"sleep 10\"}",
         &out, summary, sizeof summary);
    free(out);
    sleep_ms(300);
    char *big = (char *)malloc(8300);
    char *args = (char *)malloc(9000);
    check(big && args, "review: write-refusal fixtures allocate");
    if (big && args) {
        memset(big, 'x', 8192);
        big[8192] = '\0';
        snprintf(args, 9000, "{\"session\":\"s1\",\"text\":\"%s\"}", big);
        int refused = 0;
        for (int i = 0; i < 24 && !refused; i++) {
            rc = call(&cfg, "stdio", "shell_write", args,
                      &out, summary, sizeof summary);
            if (rc == 1 && contains(out, "failed")) refused = 1;
            free(out);
        }
        check(refused,
              "review: a write the child never reads is refused, not hung");
    }
    free(big);
    free(args);
    call(&cfg, "stdio", "shell_close", "{\"session\":\"s1\"}",
         &out, summary, sizeof summary);
    free(out);

    /* A spawned child sees only its own stdio: a file the test
     * process happens to hold open must not appear in the
     * child's /proc/self/fd listing. */
    tether_console_reset_state();
    char sentinel[600];
    snprintf(sentinel, sizeof sentinel, "%s/sentinel.txt", g_home);
    int sfd = open(sentinel, O_CREAT | O_RDWR, 0600);
    check(sfd >= 0, "review: sentinel file opens");
    call(&cfg, "stdio", "job_start",
         "{\"command\":\"ls -l /proc/self/fd\"}",
         &out, summary, sizeof summary);
    free(out);
    const char *got = drain_until(&cfg, "job_status", "job", "j1",
                                  "state: exited", 40);
    check(contains(got, "state: exited"),
          "review: the fd-listing job exits");
    rc = call(&cfg, "stdio", "job_output", "{\"job\":\"j1\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, " -> "),
          "review: the fd listing was collected");
    check(rc == 0 && !contains(out, "sentinel.txt"),
          "review: the server's open files do not leak into children");
    free(out);
    if (sfd >= 0) close(sfd);
    tether_console_stop_all();
}
#endif /* !_WIN32 */

int main(void) {
    snprintf(g_home, sizeof g_home, "/tmp/console-test-%ld",
             (long)
#ifndef _WIN32
             getpid()
#else
             GetCurrentProcessId()
#endif
    );
    snprintf(g_root, sizeof g_root, "%s/root", g_home);
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "mkdir -p %s/sub", g_root);
    if (system(cmd) != 0) { printf("FAIL: setup\n"); return 1; }
    /* The file roots are stored canonical, as config load makes
     * them; canonicalize the scratch root the same way. */
    char canon[512];
    if (tether_canonicalize(g_root, canon, sizeof canon))
        snprintf(g_root, sizeof g_root, "%s", canon);
    snprintf(g_requests, sizeof g_requests,
             "%s/permission-requests.log", g_home);

    test_ring();
    test_ids();
    test_fragment();
    test_ask_first();
    test_kill_switch();
#ifndef _WIN32
    test_flows();
    test_review_regressions();
#endif

    tether_console_stop_all();
    printf("test_console: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
