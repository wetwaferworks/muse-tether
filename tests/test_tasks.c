/* test_tasks.c - bench unit test for the task system
 * (server/tasks.c): tasks with codes, saved answers and
 * files, follow-ups under the same code, and oneshot driver
 * dispatch.
 *
 * Exercises everything the bench honestly can:
 *  - the pure helpers: the code shape (the zero-padded
 *    canonical form parses; value 0 and ten digits do not),
 *    the one transition table, attachment name sanitizing
 *  - the tools fragment parses and registers five tools
 *  - ask-first: create, dispatch-create, reply, and close
 *    each fail closed under their own subjects and are
 *    recorded; a refused dispatch creates nothing at all;
 *    list and get stay ungated
 *  - the store through the tool layer in always-allow:
 *    allocation, non-reuse after close, state flow, the
 *    closed-task refusals, attachment bytes on disk identical
 *    to what was sent, an oversize attachment refused before
 *    anything is recorded
 *  - persistence: a fresh config over the same data dir sees
 *    every task and its state, and the counter survives; the
 *    counter file deleted, the codes on disk still prevent
 *    reuse
 *  - on POSIX (the bench), real driver dispatch through the
 *    tool layer: /bin/cat answers with the brief itself, a
 *    failing driver lands honestly (task open, note on the
 *    thread, error result), an unconfigured label dispatches
 *    nothing, the kill switch skips dispatch, and a sleeping
 *    driver times out under the bench timeout hook
 *
 * The Windows driver process layer is cross-compiled by the
 * build check but cannot execute on the bench; its live
 * proof awaits the workstation, and nothing here pretends
 * otherwise. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

#include "../server/tasks.h"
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

static char g_home[512];
static char g_requests[600];

static void make_cfg(TetherConfig *cfg, PermissionMode mode) {
    memset(cfg, 0, sizeof *cfg);
    cfg->permission_mode = mode;
    snprintf(cfg->data_dir, sizeof cfg->data_dir, "%s", g_home);
    snprintf(cfg->journal_path, sizeof cfg->journal_path,
             "%s/tether.journal", g_home);
    snprintf(cfg->requests_path, sizeof cfg->requests_path,
             "%s", g_requests);
    snprintf(cfg->grants_path, sizeof cfg->grants_path,
             "%s/grants.txt", g_home);
    snprintf(cfg->stop_path, sizeof cfg->stop_path,
             "%s/tether.stop", g_home);
}

static void add_driver(TetherConfig *cfg, const char *name,
                       const char *command) {
    TetherTaskDriver *d = &cfg->task_drivers[cfg->task_driver_count++];
    snprintf(d->name, sizeof d->name, "%s", name);
    snprintf(d->command, sizeof d->command, "%s", command);
}

/* Run one task tool; returns the tool's rc, output in out
 * (caller frees), and the journal summary. */
static int call(TetherConfig *cfg, const char *name,
                const char *args_json, char **out_text,
                char *summary, size_t summary_len) {
    char err[128];
    Json *args = json_parse(args_json, err, sizeof err);
    if (!args) { *out_text = NULL; return -99; }
    StrBuf out;
    sb_init(&out);
    if (summary && summary_len) summary[0] = '\0';
    int rc = tether_tasks_tool_call(cfg, "stdio", name, args, &out,
                                    summary, summary_len);
    json_free(args);
    *out_text = out.buf ? out.buf : strdup("");
    return rc;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static int file_contains(const char *path, const char *needle) {
    char *text = read_file(path);
    int found = contains(text, needle);
    free(text);
    return found;
}

static void test_pure_helpers(void) {
    long v = 0;
    check(tether_tasks_parse_code("T-0001", &v) && v == 1,
          "code: T-0001 parses to 1");
    check(tether_tasks_parse_code("T-1", &v) && v == 1,
          "code: T-1 parses to the same task");
    check(tether_tasks_parse_code("T-123456789", &v) && v == 123456789,
          "code: nine digits parse");
    check(!tether_tasks_parse_code("T-0", &v), "code: T-0 refused");
    check(!tether_tasks_parse_code("T-0000", &v),
          "code: T-0000 refused (value 0)");
    check(!tether_tasks_parse_code("T-", &v), "code: bare T- refused");
    check(!tether_tasks_parse_code("T-1234567890", &v),
          "code: ten digits refused");
    check(!tether_tasks_parse_code("X-0001", &v),
          "code: wrong prefix refused");
    check(!tether_tasks_parse_code("T-01a", &v),
          "code: trailing junk refused");
    check(!tether_tasks_parse_code(NULL, &v), "code: NULL refused");

    char buf[32];
    tether_tasks_format_code(1, buf, sizeof buf);
    check(strcmp(buf, "T-0001") == 0, "format: 1 is T-0001");
    tether_tasks_format_code(9999, buf, sizeof buf);
    check(strcmp(buf, "T-9999") == 0, "format: 9999 is T-9999");
    tether_tasks_format_code(10000, buf, sizeof buf);
    check(strcmp(buf, "T-10000") == 0, "format: 10000 grows a digit");

    char next[16];
    check(tether_tasks_transition("open", TETHER_TASK_ACT_FOLLOWUP,
                                  next, sizeof next) &&
              strcmp(next, "open") == 0,
          "transition: follow-up keeps open");
    check(tether_tasks_transition("open", TETHER_TASK_ACT_ANSWER,
                                  next, sizeof next) &&
              strcmp(next, "answered") == 0,
          "transition: answer answers an open task");
    check(tether_tasks_transition("working", TETHER_TASK_ACT_ANSWER,
                                  next, sizeof next) &&
              strcmp(next, "answered") == 0,
          "transition: answer answers a working task");
    check(!tether_tasks_transition("closed", TETHER_TASK_ACT_FOLLOWUP,
                                   next, sizeof next),
          "transition: closed takes no follow-up");
    check(!tether_tasks_transition("closed", TETHER_TASK_ACT_ANSWER,
                                   next, sizeof next),
          "transition: closed takes no answer");
    check(!tether_tasks_transition("closed", TETHER_TASK_ACT_CLOSE,
                                   next, sizeof next),
          "transition: closed cannot close again");
    check(tether_tasks_transition("answered", TETHER_TASK_ACT_CLOSE,
                                  next, sizeof next) &&
              strcmp(next, "closed") == 0,
          "transition: answered can close");
    check(tether_tasks_transition("open",
                                  TETHER_TASK_ACT_DISPATCH_BEGIN,
                                  next, sizeof next) &&
              strcmp(next, "working") == 0,
          "transition: dispatch begins from open only");
    check(!tether_tasks_transition("answered",
                                   TETHER_TASK_ACT_DISPATCH_BEGIN,
                                   next, sizeof next),
          "transition: no dispatch from answered");
    check(tether_tasks_transition("working",
                                  TETHER_TASK_ACT_DISPATCH_FAIL,
                                  next, sizeof next) &&
              strcmp(next, "open") == 0,
          "transition: failed dispatch returns to open");

    char safe[256];
    check(tether_tasks_sanitize_name("notes.md", safe, sizeof safe) &&
              strcmp(safe, "notes.md") == 0,
          "sanitize: a plain name survives");
    check(tether_tasks_sanitize_name("sub/dir\\evil name!.txt", safe,
                                     sizeof safe) &&
              strcmp(safe, "evil_name_.txt") == 0,
          "sanitize: basename taken, unsafe chars folded");
    check(tether_tasks_sanitize_name("../x.txt", safe, sizeof safe) &&
              strcmp(safe, "x.txt") == 0,
          "sanitize: dotdot cannot escape");
    check(!tether_tasks_sanitize_name("...", safe, sizeof safe),
          "sanitize: all-dots refused");
    check(!tether_tasks_sanitize_name("", safe, sizeof safe),
          "sanitize: empty refused");
}

static void test_fragment(void) {
    char err[128];
    Json *root = json_parse(TETHER_TASKS_TOOLS_JSON, err, sizeof err);
    check(root != NULL, "fragment: tasks JSON parses");
    if (root) {
        check(root->type == JSON_ARRAY && (int)root->count == 5,
              "fragment: exactly five tools");
        const char *want[5] = { "task_create", "task_list",
                                "task_get", "task_reply",
                                "task_close" };
        int all = 1;
        for (int i = 0; i < 5 && i < (int)root->count; i++) {
            const char *name =
                json_get_string(root->items[i], "name", NULL);
            if (!name || strcmp(name, want[i]) != 0) all = 0;
        }
        check(all, "fragment: the five task tools, in order");
        json_free(root);
    }
    check(tether_tasks_register() == 5, "register: reports five");
}

static void test_ask_first(void) {
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ASK_FIRST);
    add_driver(&cfg, "echoer", "/bin/cat");
    char *out = NULL, summary[256];

    int rc = call(&cfg, "task_create",
                  "{\"brief\":\"Write the notes\"}", &out, summary,
                  sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: task_create refused");
    check(strcmp(summary, "task_create") == 0,
          "ask-first: create summary is its subject");
    free(out);
    check(file_contains(g_requests, "task_create"),
          "ask-first: the create request was recorded");
    TetherTaskInfo infos[8];
    check(tether_tasks_scan(cfg.data_dir, infos, 8) == 0,
          "ask-first: a refused create leaves no task");

    rc = call(&cfg, "task_create",
              "{\"brief\":\"Echo\",\"driver\":\"echoer\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: dispatch create refused");
    check(strcmp(summary, "task_dispatch echoer") == 0,
          "ask-first: dispatch summary is the dispatch subject");
    free(out);
    check(file_contains(g_requests, "task_dispatch echoer"),
          "ask-first: the dispatch request was recorded");
    check(tether_tasks_scan(cfg.data_dir, infos, 8) == 0,
          "ask-first: a refused dispatch creates nothing");

    rc = call(&cfg, "task_reply",
              "{\"code\":\"T-0001\",\"text\":\"hi\"}", &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted") &&
              strcmp(summary, "task_reply T-0001") == 0,
          "ask-first: task_reply refused under its subject");
    free(out);
    rc = call(&cfg, "task_close", "{\"code\":\"T-0001\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted") &&
              strcmp(summary, "task_close T-0001") == 0,
          "ask-first: task_close refused under its subject");
    free(out);

    rc = call(&cfg, "task_list", "{}", &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "tasks: 0"),
          "ask-first: task_list is read-only and ungated");
    free(out);
    rc = call(&cfg, "task_get", "{\"code\":\"T-0001\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && !contains(out, "Permission not granted") &&
              contains(out, "no task with that code"),
          "ask-first: task_get is ungated (plain not-found)");
    free(out);

    rc = call(&cfg, "task_bogus", "{}", &out, summary, sizeof summary);
    check(rc == -1, "unknown task tool name returns -1");
    free(out);
}

static void test_store_flows(void) {
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    char *out = NULL, summary[256];

    int rc = call(&cfg, "task_create",
                  "{\"brief\":\"Write the launch notes\"}", &out,
                  summary, sizeof summary);
    check(rc == 0 && contains(out, "task: T-0001") &&
              contains(out, "state: open"),
          "create: the first task is T-0001, open");
    free(out);
    rc = call(&cfg, "task_create",
              "{\"brief\":\"Second task\"}", &out, summary,
              sizeof summary);
    check(rc == 0 && contains(out, "task: T-0002"),
          "create: the second task is T-0002");
    free(out);

    rc = call(&cfg, "task_list", "{}", &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "tasks: 2") &&
              contains(out, "T-0001 [open]") &&
              contains(out, "Write the launch notes"),
          "list: both tasks with states and briefs");
    free(out);
    rc = call(&cfg, "task_list", "{\"state\":\"answered\"}", &out,
              summary, sizeof summary);
    check(rc == 0 && contains(out, "tasks: 0"),
          "list: the state filter filters");
    free(out);
    rc = call(&cfg, "task_list", "{\"state\":\"bogus\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "unknown state"),
          "list: an unknown state is refused plainly");
    free(out);

    rc = call(&cfg, "task_reply",
              "{\"code\":\"T-0001\",\"text\":\"Started this "
              "morning\"}", &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "followup recorded (state: open)"),
          "reply: a follow-up lands, state stays open");
    free(out);
    rc = call(&cfg, "task_reply",
              "{\"code\":\"T-0001\",\"text\":\"Here is the draft\","
              "\"kind\":\"answer\"}", &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "answer recorded (state: "
                                   "answered)"),
          "reply: an answer moves the task to answered");
    free(out);

    /* Attachment: bytes with quotes, a newline, and UTF-8 must
     * land on disk byte-identical. */
    const char *payload = "# Launch\nline \"two\" \xc3\xa9\nend";
    char args[1024];
    StrBuf ab;
    sb_init(&ab);
    sb_puts(&ab, "{\"code\":\"T-0001\",\"text\":\"Draft attached\","
                 "\"attachment_name\":\"sub/evil name!.md\","
                 "\"attachment_text\":");
    sb_put_json_string(&ab, payload);
    sb_putc(&ab, '}');
    snprintf(args, sizeof args, "%s", ab.buf);
    sb_free(&ab);
    rc = call(&cfg, "task_reply", args, &out, summary, sizeof summary);
    check(rc == 0, "attach: the reply with attachment lands");
    free(out);
    char apath[700];
    snprintf(apath, sizeof apath,
             "%s/tasks/T-0001/attachments/evil_name_.md", g_home);
    char *on_disk = read_file(apath);
    check(on_disk && strcmp(on_disk, payload) == 0,
          "attach: bytes on disk are byte-identical");
    free(on_disk);
    rc = call(&cfg, "task_get", "{\"code\":\"T-0001\"}", &out,
              summary, sizeof summary);
    check(rc == 0 && contains(out, "attachments: 1") &&
              contains(out, "evil_name_.md") &&
              contains(out, "Here is the draft") &&
              contains(out, "[brief]") &&
              contains(out, "[answer stdio]"),
          "get: header, attachment list, and thread in order");
    free(out);

    /* An oversize attachment is refused before anything is
     * recorded: the follow-up text must not reach the thread. */
    size_t big_len = TETHER_TASK_ATTACH_MAX + 1;
    char *big = (char *)malloc(big_len + 1);
    memset(big, 'x', big_len);
    big[big_len] = '\0';
    StrBuf bb;
    sb_init(&bb);
    sb_puts(&bb, "{\"code\":\"T-0002\",\"text\":\"SHOULD NOT "
                 "LAND\",\"attachment_name\":\"big.bin\","
                 "\"attachment_text\":");
    sb_put_json_string(&bb, big);
    sb_putc(&bb, '}');
    free(big);
    rc = call(&cfg, "task_reply", bb.buf, &out, summary,
              sizeof summary);
    sb_free(&bb);
    check(rc == 1 && contains(out, "the limit is"),
          "attach: oversize refused with the limit stated");
    free(out);
    rc = call(&cfg, "task_get", "{\"code\":\"T-0002\"}", &out,
              summary, sizeof summary);
    check(rc == 0 && !contains(out, "SHOULD NOT LAND"),
          "attach: the refused call recorded nothing");
    free(out);

    rc = call(&cfg, "task_close", "{\"code\":\"T-0001\"}", &out,
              summary, sizeof summary);
    check(rc == 0 && contains(out, "T-0001: closed"),
          "close: the task closes");
    free(out);
    rc = call(&cfg, "task_reply",
              "{\"code\":\"T-0001\",\"text\":\"too late\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "the task is closed"),
          "close: a closed task takes no reply");
    free(out);
    rc = call(&cfg, "task_close", "{\"code\":\"T-0001\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "already closed"),
          "close: closing twice is refused plainly");
    free(out);
    rc = call(&cfg, "task_get", "{\"code\":\"T-0001\"}", &out,
              summary, sizeof summary);
    check(rc == 0 && contains(out, "state: closed"),
          "close: a closed task stays readable");
    free(out);

    rc = call(&cfg, "task_create", "{\"brief\":\"Third task\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "task: T-0003"),
          "codes: a closed task's code is never reused");
    free(out);

    rc = call(&cfg, "task_get", "{\"code\":\"bogus\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "not a task code"),
          "get: a malformed code is refused before any lookup");
    free(out);
    rc = call(&cfg, "task_get", "{\"code\":\"T-9999\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "no task with that code"),
          "get: an unknown code is a plain not-found");
    free(out);

    /* Persistence: a fresh config over the same data dir (the
     * restart) sees every task and its folded state, and the
     * counter keeps its place. */
    TetherConfig cfg2;
    make_cfg(&cfg2, PERM_ALWAYS_ALLOW);
    TetherTaskInfo infos[8];
    int n = tether_tasks_scan(cfg2.data_dir, infos, 8);
    check(n == 3, "persistence: three tasks survive the restart");
    check(n == 3 && strcmp(infos[0].state, "closed") == 0 &&
              strcmp(infos[1].state, "open") == 0 &&
              strcmp(infos[2].code, "T-0003") == 0,
          "persistence: states fold back exactly");
    rc = call(&cfg2, "task_create", "{\"brief\":\"Fourth task\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "task: T-0004"),
          "persistence: allocation continues after the restart");
    free(out);

    /* The counter file lost: the codes on disk still prevent
     * reuse. */
    char cpath[700];
    snprintf(cpath, sizeof cpath, "%s/task-counter.txt", g_home);
    remove(cpath);
    rc = call(&cfg2, "task_create", "{\"brief\":\"Fifth task\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "task: T-0005"),
          "codes: disk scan prevents reuse without the counter");
    free(out);
}

#ifndef _WIN32
static void test_driver_flows(void) {
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    add_driver(&cfg, "echoer", "/bin/cat");
    add_driver(&cfg, "failer", "/bin/false");
    add_driver(&cfg, "sleeper", "/bin/sleep 5");
    char *out = NULL, summary[256];

    int rc = call(&cfg, "task_create",
                  "{\"brief\":\"Echo this brief\",\"driver\":"
                  "\"echoer\"}", &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "state: answered") &&
              contains(out, "driver: echoer"),
          "driver: /bin/cat answers and the task is answered");
    free(out);
    /* The code is the newest one; find it through the list. */
    TetherTaskInfo infos[16];
    int n = tether_tasks_scan(cfg.data_dir, infos, 16);
    const char *echo_code = n ? infos[n - 1].code : "";
    char get_args[128];
    snprintf(get_args, sizeof get_args, "{\"code\":\"%s\"}",
             echo_code);
    rc = call(&cfg, "task_get", get_args, &out, summary,
              sizeof summary);
    check(rc == 0 && contains(out, "[answer echoer] Echo this brief"),
          "driver: the answer text is the driver's own stdout");
    free(out);

    rc = call(&cfg, "task_create",
              "{\"brief\":\"Will fail\",\"driver\":\"failer\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "exited with code 1") &&
              contains(out, "state: open"),
          "driver: a failing driver is an honest error");
    free(out);
    n = tether_tasks_scan(cfg.data_dir, infos, 16);
    check(n > 0 && strcmp(infos[n - 1].state, "open") == 0,
          "driver: the failed task is back to open");
    snprintf(get_args, sizeof get_args, "{\"code\":\"%s\"}",
             infos[n - 1].code);
    rc = call(&cfg, "task_get", get_args, &out, summary,
              sizeof summary);
    check(rc == 0 && contains(out, "its output was not recorded "
                                   "as an answer"),
          "driver: the failure is a note on the thread");
    free(out);

    rc = call(&cfg, "task_create",
              "{\"brief\":\"No such driver\",\"driver\":\"ghost\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "No driver is configured") &&
              contains(out, "state: open"),
          "driver: an unconfigured label dispatches nothing");
    free(out);

    /* Kill switch: dispatch is skipped, the task stays a work
     * item, and the thread says why. */
    char stop_path[700];
    snprintf(stop_path, sizeof stop_path, "%s/tether.stop", g_home);
    FILE *sf = fopen(stop_path, "w");
    if (sf) fclose(sf);
    rc = call(&cfg, "task_create",
              "{\"brief\":\"Do not dispatch\",\"driver\":\"echoer\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "kill switch") &&
              contains(out, "state: open"),
          "driver: the kill switch skips dispatch");
    free(out);
    n = tether_tasks_scan(cfg.data_dir, infos, 16);
    snprintf(get_args, sizeof get_args, "{\"code\":\"%s\"}",
             infos[n - 1].code);
    rc = call(&cfg, "task_get", get_args, &out, summary,
              sizeof summary);
    check(rc == 0 && contains(out, "kill switch (tether.stop) is "
                                   "engaged"),
          "driver: the skip is a note on the thread");
    free(out);
    remove(stop_path);

    tether_tasks_set_dispatch_timeout_ms(300);
    rc = call(&cfg, "task_create",
              "{\"brief\":\"Too slow\",\"driver\":\"sleeper\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "did not finish"),
          "driver: a sleeping driver times out honestly");
    free(out);
    tether_tasks_set_dispatch_timeout_ms(0);
    n = tether_tasks_scan(cfg.data_dir, infos, 16);
    check(n > 0 && strcmp(infos[n - 1].state, "open") == 0,
          "driver: the timed-out task is back to open");
}
#endif /* !_WIN32 */

int main(void) {
    char tmpl[] = "/tmp/tether-tasks-test-XXXXXX";
    if (!mkdtemp(tmpl)) { perror("mkdtemp"); return 1; }
    snprintf(g_home, sizeof g_home, "%s", tmpl);
    snprintf(g_requests, sizeof g_requests, "%s/permission-requests.log",
             g_home);

    test_pure_helpers();
    test_fragment();
    test_ask_first();
    test_store_flows();
#ifndef _WIN32
    test_driver_flows();
#endif

    printf("test_tasks: %d checks, %d failures\n", g_pass + g_fail,
           g_fail);
    return g_fail ? 1 : 0;
}
