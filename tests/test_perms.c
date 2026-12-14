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

/* ---------- Phase 2: four-field lines, classes, prompts ---------- */

static void test_parser_phase2(void) {
    MtPermEntry e;
    /* Legacy lines gain the additive fields with the stdio /
     * shell_exec defaults. */
    CHECK(perms_parse_line("2026-12-13T10:00:00Z\tPENDING\tgit status\n", &e) == 1 &&
          strcmp(e.origin, "stdio") == 0,
          "phase2: legacy line origin is stdio");
    CHECK(strcmp(e.tool_class, "shell_exec") == 0,
          "phase2: legacy line class is shell_exec");

    CHECK(perms_parse_line("2026-12-13T10:05:00Z\tPENDING\tstdio\tlist_dir /tmp/tree\n", &e) == 1,
          "phase2: four-field list_dir line parses");
    CHECK(strcmp(e.origin, "stdio") == 0 &&
          strcmp(e.tool_class, "list_dir") == 0,
          "phase2: list_dir origin and class");
    CHECK(strcmp(e.command, "list_dir /tmp/tree") == 0,
          "phase2: subject rides in the command field");
    CHECK(strcmp(e.key, "2026-12-13T10:05:00Z\tPENDING\tstdio\tlist_dir /tmp/tree") == 0,
          "phase2: key is the full four-field line");

    CHECK(perms_parse_line("2026-12-13T10:06:00Z\tPENDING\ttailnet\tread_file /tmp/tree/a.txt\n", &e) == 1 &&
          strcmp(e.origin, "tailnet") == 0 &&
          strcmp(e.tool_class, "read_file") == 0,
          "phase2: tailnet read_file class derived");
    CHECK(perms_parse_line("2026-12-13T10:07:00Z\tPENDING\tstdio\twrite_file /tmp/tree/notes.txt (42 bytes)\n", &e) == 1 &&
          strcmp(e.tool_class, "write_file") == 0,
          "phase2: write_file class derived");
    CHECK(perms_parse_line("2026-12-13T10:08:00Z\tPENDING\tstdio\trun_build tether\n", &e) == 1 &&
          strcmp(e.tool_class, "run_build") == 0,
          "phase2: run_build class derived");
    CHECK(perms_parse_line("2026-12-13T10:09:00Z\tPENDING\ttailnet\tcapture_screen\n", &e) == 1 &&
          strcmp(e.tool_class, "capture_screen") == 0 &&
          strcmp(e.command, "capture_screen") == 0,
          "phase2: capture_screen class derived");

    /* A tailnet shell command has no tool prefix: the subject is
     * the command itself and the class falls through to shell_exec. */
    CHECK(perms_parse_line("2026-12-13T10:10:00Z\tPENDING\ttailnet\tgit status\n", &e) == 1 &&
          strcmp(e.origin, "tailnet") == 0 &&
          strcmp(e.tool_class, "shell_exec") == 0 &&
          strcmp(e.command, "git status") == 0,
          "phase2: tailnet shell command is shell_exec");
    CHECK(perms_parse_line("2026-12-13T10:11:00Z\tPENDING\tstdio\tfrobnicate /x\n", &e) == 1 &&
          strcmp(e.tool_class, "shell_exec") == 0,
          "phase2: unknown first token falls through to shell_exec");

    CHECK(perms_parse_line("2026-12-13T10:12:00Z\tPENDING\t\tgit status\n", &e) == 0,
          "phase2: four-field line with empty origin rejected");
    CHECK(perms_parse_line("2026-12-13T10:12:00Z\tPENDING\ttailnet\t\n", &e) == 0,
          "phase2: four-field line with empty subject rejected");

    /* Prompt text: write_file names path and byte count as such. */
    char prompt[PERMS_PROMPT_BUF];
    perms_parse_line("2026-12-13T10:07:00Z\tPENDING\tstdio\twrite_file /tmp/tree/notes.txt (42 bytes)\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "Tool: write_file") != NULL &&
          strstr(prompt, "Class: write_file") != NULL,
          "phase2 prompt: write_file tool and class named");
    CHECK(strstr(prompt, "path: /tmp/tree/notes.txt") != NULL,
          "phase2 prompt: write_file path read as a path");
    CHECK(strstr(prompt, "Byte count") != NULL &&
          strstr(prompt, "42 bytes") != NULL,
          "phase2 prompt: write_file byte count named");
    CHECK(strstr(prompt, "as recorded") != NULL,
          "phase2 prompt: recorded-form caveat kept");

    /* Prompt text: capture_screen names the requesting connection,
     * and a tailnet entry says the call arrived over the tailnet. */
    perms_parse_line("2026-12-13T10:09:00Z\tPENDING\ttailnet\tcapture_screen\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "screenshot was requested") != NULL,
          "phase2 prompt: capture_screen states a screenshot was requested");
    CHECK(strstr(prompt, "'tailnet' connection") != NULL,
          "phase2 prompt: capture_screen names the connection (origin)");
    CHECK(strstr(prompt, "arrived over the tailnet") != NULL,
          "phase2 prompt: tailnet entry says it arrived over the tailnet");

    perms_parse_line("2026-12-13T10:10:00Z\tPENDING\ttailnet\tgit status\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "arrived over the tailnet") != NULL,
          "phase2 prompt: tailnet shell entry says it arrived over the tailnet");
    perms_parse_line("2026-12-13T10:00:00Z\tPENDING\tgit status\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "arrived over the tailnet") == NULL,
          "phase2 prompt: stdio entry makes no tailnet claim");

    /* Phase 4 (F-09/F-10, U-10): the server-hands subjects derive
     * their own classes instead of falling back to shell_exec,
     * and their cards render under their own names. */
    static const struct { const char *subject; const char *cls; } hands[] = {
        { "list_windows", "list_windows" },
        { "list_processes", "list_processes" },
        { "process_start C:\\Tools\\thing.exe", "process_start" },
        { "process_focus 4242", "process_focus" },
        { "process_stop 4242", "process_stop" },
        { "clipboard_read", "clipboard_read" },
        { "clipboard_write (128 bytes)", "clipboard_write" },
    };
    for (size_t i = 0; i < sizeof hands / sizeof hands[0]; i++) {
        char line[600];
        snprintf(line, sizeof line,
                 "2026-12-13T11:00:00Z\tPENDING\tstdio\t%s\n",
                 hands[i].subject);
        CHECK(perms_parse_line(line, &e) == 1 &&
              strcmp(e.tool_class, hands[i].cls) == 0,
              "phase4: hands subject derives its own class");
        char want[64];
        snprintf(want, sizeof want, "Tool: %s", hands[i].cls);
        perms_format_prompt(&e, prompt, sizeof prompt);
        CHECK(strstr(prompt, want) != NULL,
              "phase4 prompt: hands class named as the tool");
    }
    /* Near-miss prefixes still fall through to shell_exec: class
     * derivation matches the whole first token, never a prefix. */
    CHECK(perms_parse_line("2026-12-13T11:01:00Z\tPENDING\tstdio\tprocess_startx /y\n", &e) == 1 &&
          strcmp(e.tool_class, "shell_exec") == 0,
          "phase4: process_startx is not process_start");
    CHECK(perms_parse_line("2026-12-13T11:02:00Z\tPENDING\tstdio\tclipboard_readall\n", &e) == 1 &&
          strcmp(e.tool_class, "shell_exec") == 0,
          "phase4: clipboard_readall is not clipboard_read");
    /* Prompt specifics for the new classes. */
    perms_parse_line("2026-12-13T11:03:00Z\tPENDING\ttailnet\tclipboard_write (128 bytes)\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "clipboard") != NULL &&
          strstr(prompt, "128 bytes") != NULL,
          "phase4 prompt: clipboard_write names the byte count");
    perms_parse_line("2026-12-13T11:04:00Z\tPENDING\tstdio\tprocess_stop 4242\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "Stopping a process") != NULL &&
          strstr(prompt, "4242") != NULL,
          "phase4 prompt: process_stop states the action and subject");
    perms_parse_line("2026-12-13T11:05:00Z\tPENDING\tstdio\tlist_windows\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "windows open on this machine") != NULL,
          "phase4 prompt: list_windows states what was requested");
}

/* ---------- Phase 4 F-01: input subjects ---------- */

static void test_parser_input(void) {
    MtPermEntry e;
    char prompt[PERMS_PROMPT_BUF];
    static const struct { const char *subject; const char *cls; } input[] = {
        { "mouse_move", "mouse_move" },
        { "mouse_click", "mouse_click" },
        { "mouse_scroll", "mouse_scroll" },
        { "key_press ctrl+alt+tab", "key_press" },
        { "type_text (18 chars)", "type_text" },
    };
    for (size_t i = 0; i < sizeof input / sizeof input[0]; i++) {
        char line[600];
        snprintf(line, sizeof line,
                 "2026-12-13T12:00:00Z\tPENDING\tstdio\t%s\n",
                 input[i].subject);
        CHECK(perms_parse_line(line, &e) == 1 &&
              strcmp(e.tool_class, input[i].cls) == 0,
              "f01: input subject derives its own class");
        char want[64];
        snprintf(want, sizeof want, "Tool: %s", input[i].cls);
        perms_format_prompt(&e, prompt, sizeof prompt);
        CHECK(strstr(prompt, want) != NULL,
              "f01 prompt: input class named as the tool");
    }
    /* Near-miss prefixes still fall through to shell_exec. */
    CHECK(perms_parse_line("2026-12-13T12:01:00Z\tPENDING\tstdio\tmouse_mover 1 2\n", &e) == 1 &&
          strcmp(e.tool_class, "shell_exec") == 0,
          "f01: mouse_mover is not mouse_move");
    CHECK(perms_parse_line("2026-12-13T12:02:00Z\tPENDING\tstdio\ttype_textual (3 chars)\n", &e) == 1 &&
          strcmp(e.tool_class, "shell_exec") == 0,
          "f01: type_textual is not type_text");
    CHECK(perms_parse_line("2026-12-13T12:03:00Z\tPENDING\tstdio\tkey_pressed enter\n", &e) == 1 &&
          strcmp(e.tool_class, "shell_exec") == 0,
          "f01: key_pressed is not key_press");
    /* Prompt specifics. */
    perms_parse_line("2026-12-13T12:04:00Z\tPENDING\ttailnet\ttype_text (18 chars)\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "18 characters") != NULL,
          "f01 prompt: type_text states the recorded character count");
    CHECK(strstr(prompt, "never recorded") != NULL,
          "f01 prompt: type_text states the content is never recorded");
    perms_parse_line("2026-12-13T12:05:00Z\tPENDING\tstdio\tmouse_move\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "mouse pointer") != NULL,
          "f01 prompt: mouse_move states what would happen");
    perms_parse_line("2026-12-13T12:06:00Z\tPENDING\tstdio\tkey_press ctrl+alt+tab\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "key chord") != NULL &&
          strstr(prompt, "ctrl+alt+tab") != NULL,
          "f01 prompt: key_press states the chord action");
    /* A type_text subject without the recorded count shape still
     * renders its class line, with no invented count. */
    perms_parse_line("2026-12-13T12:07:00Z\tPENDING\tstdio\ttype_text\n", &e);
    perms_format_prompt(&e, prompt, sizeof prompt);
    CHECK(strstr(prompt, "Typing text") != NULL &&
          strstr(prompt, "Character count recorded") == NULL,
          "f01 prompt: bare type_text invents no count");
}

/* ---------- Phase 2: listener-line parse ---------- */

static void test_listener_line(void) {
    char out[128];
    CHECK(perms_parse_listener_line(
              "os: test\nlistener: listening 100.64.0.1:8737\nuptime: 5\n",
              out, sizeof out) == 1 &&
          strcmp(out, "listening 100.64.0.1:8737") == 0,
          "listener: line extracted from machine_status text");
    CHECK(perms_parse_listener_line("listener: off", out, sizeof out) == 1 &&
          strcmp(out, "off") == 0,
          "listener: final line without newline parses");
    CHECK(perms_parse_listener_line("listener: connected 100.64.0.2\r\n",
                                    out, sizeof out) == 1 &&
          strcmp(out, "connected 100.64.0.2") == 0,
          "listener: CRLF value is clean");
    CHECK(perms_parse_listener_line("os: test\nuptime: 5\n",
                                    out, sizeof out) == 0 && out[0] == '\0',
          "listener: absent line returns 0 and empty out (no guessing)");
    CHECK(perms_parse_listener_line("listener:\n", out, sizeof out) == 0,
          "listener: empty value counts as absent");
    CHECK(perms_parse_listener_line("notlistener: off\n",
                                    out, sizeof out) == 0,
          "listener: prefix must start the line");
    CHECK(perms_parse_listener_line(NULL, out, sizeof out) == 0,
          "listener: NULL text returns 0");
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

/* ---------- Phase 2: allow-once grant without re-issue ---------- */

static void test_allow_once_grant(void) {
    perms_init();
    MtPermEntry e;
    CHECK(perms_parse_line("2026-12-13T11:00:00Z\tPENDING\ttailnet\twrite_file /tmp/tree/notes.txt (42 bytes)\n", &e) == 1,
          "grant: tailnet write_file entry parses");
    CHECK(perms_allow_once_grant(&e) == 1, "grant: grant succeeds");
    const char *grants = read_text("grants.txt");
    CHECK(grants && count_occurrences(grants,
              "write_file /tmp/tree/notes.txt (42 bytes)\n") == 1,
          "grant: exact-subject transient line is in grants.txt");
    const char *companion = read_text("grants-transient.txt");
    CHECK(companion && strstr(companion,
              "write_file /tmp/tree/notes.txt (42 bytes)") != NULL,
          "grant: companion file records the transient line");
    CHECK(perms_allow_once_in_flight() == 0,
          "grant: no re-issue in flight (nothing was re-issued)");
    const char *journal = read_text("app.journal");
    CHECK(journal && strstr(journal, "granted once") != NULL &&
          strstr(journal, "caller may retry now") != NULL,
          "grant: journal says granted once, the caller may retry now");
    CHECK(journal && strstr(journal, "no re-issue") != NULL,
          "grant: journal states plainly there was no re-issue");
    const char *resolved = read_text("perms-resolved.txt");
    CHECK(resolved && strstr(resolved, e.key) != NULL,
          "grant: entry marked resolved in app-side state");

    /* The grant stays until an existing sweep path removes it:
     * the startup sweep (perms_init) is that path. */
    CHECK(perms_init() == 1, "grant: restart init succeeds");
    grants = read_text("grants.txt");
    CHECK(grants && count_occurrences(grants,
              "write_file /tmp/tree/notes.txt (42 bytes)\n") == 0,
          "grant: startup sweep removes the transient grant");
    CHECK(!file_exists("grants-transient.txt"),
          "grant: companion file removed by the sweep");

    /* Grantability applies to subjects exactly as to commands:
     * both of these fail closed and write nothing. */
    char snapshot[65536];
    snprintf(snapshot, sizeof snapshot, "%s",
             read_text("grants.txt") ? read_text("grants.txt") : "");
    MtPermEntry bad;
    perms_parse_line("2026-12-13T11:01:00Z\tPENDING\tstdio\t# comment-like\n", &bad);
    CHECK(perms_allow_once_grant(&bad) == 0,
          "grant: '#'-leading subject refused fail-closed");
    perms_parse_line("2026-12-13T11:02:00Z\tPENDING\ttailnet\tread_file /tmp/tree/*\n", &bad);
    CHECK(perms_allow_once_grant(&bad) == 0,
          "grant: '*'-trailing subject refused (would be a prefix grant)");
    const char *after = read_text("grants.txt");
    CHECK(after && strcmp(after, snapshot) == 0,
          "grant: refused grants leave grants.txt byte-identical");
    CHECK(!file_exists("grants-transient.txt"),
          "grant: refused grants leave no companion file");
}

/* ---------- allow forever completes the flow (Defect 2) ---------- */

static void test_allow_forever_flow(void) {
    /* The plan: which entries the app re-issues under the new
     * permanent grant, and which belong to a caller who retries.
     * This is the decision main.c's Enter path acts on; before
     * the fix there was no re-issue at all, and the flow ended
     * at the grants.txt write with the request unrun. */
    MtPermEntry e;
    CHECK(perms_parse_line(
              "2026-12-14T08:00:00Z\tPENDING\tgit status\n", &e) == 1,
          "forever flow: legacy entry parses");
    CHECK(perms_forever_plan(&e) == PERMS_FOREVER_REISSUE,
          "forever flow: stdio shell_exec is re-issued");
    CHECK(perms_parse_line(
              "2026-12-14T08:00:00Z\tPENDING\ttailnet\tgit status\n",
              &e) == 1,
          "forever flow: tailnet entry parses");
    CHECK(perms_forever_plan(&e) == PERMS_FOREVER_CALLER_RETRY,
          "forever flow: a tailnet call is the caller's retry");
    CHECK(perms_parse_line(
              "2026-12-14T08:00:00Z\tPENDING\tstdio\tcapture_screen\n",
              &e) == 1,
          "forever flow: capture_screen entry parses");
    CHECK(perms_forever_plan(&e) == PERMS_FOREVER_CALLER_RETRY,
          "forever flow: a non-shell class is the caller's retry");
    CHECK(perms_forever_plan(NULL) == PERMS_FOREVER_CALLER_RETRY,
          "forever flow: no entry, no re-issue");

    /* The lifecycle against the server's REAL gate: refused,
     * allow-forever, granted; still granted after the startup
     * sweep (permanent means the gate keeps seeing it); and an
     * exact grant does not leak onto a different command. */
    TetherConfig cfg;
    tether_config_load(&cfg);
    write_text("permission-requests.log",
               "2026-12-14T08:01:00Z\tPENDING\t"
               "defect-two-probe --check\n");
    CHECK(tether_permission_check(&cfg, "defect-two-probe --check") == 0,
          "forever flow: the real gate refuses before any grant");
    perms_init();
    perms_poll();
    const MtPermEntry *found = NULL;
    for (int i = 0; i < perms_pending_count(); i++) {
        const MtPermEntry *cand = perms_pending_at(i);
        if (cand && strcmp(cand->command,
                           "defect-two-probe --check") == 0)
            found = cand;
    }
    CHECK(found != NULL, "forever flow: the refusal is pending");
    if (!found) return;
    MtPermEntry entry = *found;
    CHECK(perms_allow_forever(&entry, entry.command) == 1,
          "forever flow: allow-forever writes the grant");
    CHECK(tether_permission_check(&cfg, "defect-two-probe --check") == 1,
          "forever flow: the real gate grants the identical call");
    perms_init(); /* the startup sweep must not touch it */
    CHECK(tether_permission_check(&cfg, "defect-two-probe --check") == 1,
          "forever flow: still granted after a restart sweep");
    CHECK(tether_permission_check(&cfg, "defect-two-probe --other") == 0,
          "forever flow: a different command is still refused");
}

/* ---------- allow forever, one click (face pass) ---------- */

static void test_allow_forever_default(void) {
    /* The one-click completion the Allow forever button now
     * performs: the grant written in a single act, with the
     * entry's own recorded subject as the pattern. This is the
     * act JD's live report found missing on 2026-12-14: the old
     * button's click wrote nothing at all (it only armed an
     * Enter step in the chat input box), so from his seat the
     * button was dead. The lifecycle below runs against the
     * server's REAL gate, on a tailnet entry of the shape his
     * first-connection call took. */
    TetherConfig cfg;
    tether_config_load(&cfg);
    /* The gate the listener actually uses (the origin-carrying
     * form): its refusal is what records the four-field PENDING
     * line the app polls. (The legacy check would record a
     * stdio-shaped line for the same subject; the listener's
     * path is the one this lifecycle is about.) */
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\repos") == 0,
          "forever default: the real gate refuses before any grant");
    perms_init();
    perms_poll();
    const MtPermEntry *found = NULL;
    for (int i = 0; i < perms_pending_count(); i++) {
        const MtPermEntry *cand = perms_pending_at(i);
        if (cand && strcmp(cand->command, "list_dir R:\\repos") == 0)
            found = cand;
    }
    CHECK(found != NULL, "forever default: the refusal is pending");
    if (!found) return;
    MtPermEntry entry = *found;
    CHECK(strcmp(entry.origin, "tailnet") == 0,
          "forever default: the entry is the tailnet one");
    CHECK(perms_forever_plan(&entry) == PERMS_FOREVER_CALLER_RETRY,
          "forever default: a tailnet call stays the caller's retry");
    int before_count = perms_pending_count();
    CHECK(perms_allow_forever_default(&entry) == 1,
          "forever default: one act writes the grant");
    CHECK(perms_pending_count() == before_count - 1,
          "forever default: entry resolved by the same act");
    const char *grants = read_text("grants.txt");
    CHECK(grants && strstr(grants, "list_dir R:\\repos\n") != NULL,
          "forever default: the exact subject is in grants.txt");
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\repos") == 1,
          "forever default: the real gate grants the caller's retry");
    perms_init(); /* permanent: the startup sweep must not touch it */
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\repos") == 1,
          "forever default: still granted after a restart sweep");
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\other") == 0,
          "forever default: a different subject is still refused");
    CHECK(perms_allow_forever_default(NULL) == 0,
          "forever default: no entry, no grant");
}

/* ---------- allow once for a remote caller, against the gate ---------- */

static void test_allow_once_grant_gate(void) {
    /* The Dec 14 live shape, end to end against the server's
     * REAL gate: a tailnet list_dir is refused and recorded;
     * Allow once (grant only, no re-issue) writes the transient
     * grant; the caller's retry of the same call passes; a
     * different call still refuses; and after an app restart
     * (perms_init, whose sweep is the grant's only removal
     * path) the same retry refuses again. That last step is
     * the lifetime limit the card's outcome line must state:
     * a one-time remote grant lasts until the app restarts,
     * no longer, and nothing tells the caller. */
    TetherConfig cfg;
    tether_config_load(&cfg);
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\facepass-once") == 0,
          "once gate: the real gate refuses before any grant");
    perms_init();
    perms_poll();
    const MtPermEntry *found = NULL;
    for (int i = 0; i < perms_pending_count(); i++) {
        const MtPermEntry *cand = perms_pending_at(i);
        if (cand && strcmp(cand->command,
                           "list_dir R:\\facepass-once") == 0)
            found = cand;
    }
    CHECK(found != NULL, "once gate: the refusal is pending");
    if (!found) return;
    MtPermEntry entry = *found;
    CHECK(perms_allow_once_grant(&entry) == 1,
          "once gate: the grant-only act succeeds");
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\facepass-once") == 1,
          "once gate: the caller's retry passes under the grant");
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\elsewhere") == 0,
          "once gate: a different call is still refused");
    perms_init(); /* app restart: the startup sweep runs */
    CHECK(tether_permission_check_from(&cfg, "tailnet",
                                       "list_dir R:\\facepass-once") == 0,
          "once gate: after a restart the grant is gone and the "
          "same retry refuses again");
}

/* ---------- the outcome line for a grant nothing re-runs ---------- */

static void test_grant_outcome(void) {
    /* The feedback half of the Dec 14 finding: for a call the
     * app cannot re-drive, the click's only trace used to be
     * the grant itself, which is invisible from the owner's
     * seat until the caller happens to retry. The outcome line
     * is the visible confirmation, and it is held to the
     * mechanism: nothing re-run, why, the next try of this same
     * call covered, and the one-time grant's restart limit. */
    char out[768];
    MtPermEntry e;
    CHECK(perms_parse_line("2026-12-14T16:14:00Z\tPENDING\ttailnet\tlist_dir R:\\repos\n", &e) == 1,
          "outcome: tailnet entry parses");
    perms_grant_outcome(&e, 1, out, sizeof out);
    CHECK(strstr(out, "allowed forever") != NULL,
          "outcome: forever names the act");
    CHECK(strstr(out, "Nothing was re-run") != NULL,
          "outcome: forever states nothing was re-run");
    CHECK(strstr(out, "arrived over the tailnet") != NULL,
          "outcome: forever gives the tailnet reason");
    CHECK(strstr(out, "next try of this same call") != NULL &&
          strstr(out, "will be allowed") != NULL,
          "outcome: forever states what happens next");
    CHECK(strstr(out, "permanent grant in grants.txt") != NULL &&
          strstr(out, "`list_dir R:\\repos`") != NULL,
          "outcome: forever names the permanent grant");
    perms_grant_outcome(&e, 0, out, sizeof out);
    CHECK(strstr(out, "granted once") != NULL,
          "outcome: once names the act");
    CHECK(strstr(out, "Nothing was re-run") != NULL,
          "outcome: once states nothing was re-run");
    CHECK(strstr(out, "cleared when the app restarts") != NULL &&
          strstr(out, "will ask again") != NULL,
          "outcome: once states the restart limit");
    CHECK(perms_parse_line("2026-12-14T16:15:00Z\tPENDING\tstdio\tcapture_screen\n", &e) == 1,
          "outcome: stdio entry parses");
    perms_grant_outcome(&e, 1, out, sizeof out);
    CHECK(strstr(out, "did not send this call") != NULL &&
          strstr(out, "tailnet") == NULL,
          "outcome: a local non-shell call gets its own reason");
    perms_grant_outcome(NULL, 0, out, sizeof out);
    CHECK(out[0] != '\0',
          "outcome: no entry still composes a line");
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
    test_parser_phase2();
    test_parser_input();
    test_listener_line();
    test_grantable();
    test_poll_and_deny();
    test_allow_once();
    test_allow_once_rollback();
    test_crash_sweep();
    test_allow_forever();
    test_allow_once_grant();
    test_allow_forever_flow();
    test_allow_forever_default();
    test_allow_once_grant_gate();
    test_grant_outcome();
    test_mode_writer();
    test_mode_missing_file();
    test_kill_switch();

    printf("---\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
