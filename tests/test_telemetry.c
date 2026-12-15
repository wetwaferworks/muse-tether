/* test_telemetry.c - bench unit test for the Operator's Toolkit
 * telemetry area (docs/integration-telemetry.md): system_stats,
 * top_processes, disk_usage, toolchain_status, list_services.
 *
 * Exercises everything the bench honestly can:
 *  - the pure parsers against recorded fixtures: nvidia-smi CSV
 *    (single GPU, multi GPU, [N/A] utilization, garbage lines),
 *    /proc/<pid>/stat (including a comm with spaces and
 *    parentheses), version-probe first lines
 *  - PATH resolution against a fixture directory
 *  - the disk walker against a fixture tree, including both
 *    truncation caps
 *  - the tool layer in always-allow: real POSIX system_stats,
 *    top_processes, and toolchain_status output; disk_usage
 *    totals against the fixture; list_services' honest
 *    unavailable answer off Windows
 *  - the tool layer in ask-first: every tool fails closed and
 *    its request is recorded under the right gate subject
 *
 * The Windows implementations (system_stats/top_processes via
 * system APIs, list_services via the SCM, MSVC via vswhere) are
 * cross-compiled by build-check.sh but only the workstation can
 * prove them; nothing here pretends otherwise.
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../server/telemetry.h"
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

static char g_home[200];
static char g_requests[600];
static char g_root[4096];    /* fixture tree root (canonical);
                                realpath wants a PATH_MAX buffer */
static char g_bindir[512];   /* fixture PATH dir */

static void make_cfg(TetherConfig *cfg, PermissionMode mode) {
    memset(cfg, 0, sizeof *cfg);
    cfg->permission_mode = mode;
    snprintf(cfg->requests_path, sizeof cfg->requests_path, "%s",
             g_requests);
    snprintf(cfg->grants_path, sizeof cfg->grants_path,
             "%s/grants.txt", g_home);
}

static int call(TetherConfig *cfg, const char *name,
                const char *args_json, char **out_text,
                char *summary, size_t summary_len) {
    char err[128];
    Json *args = json_parse(args_json, err, sizeof err);
    StrBuf out;
    sb_init(&out);
    int rc = tether_telemetry_tool_call(cfg, "stdio", name, args,
                                        &out, summary, summary_len);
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

static void write_file(const char *path, const char *data) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(data, f);
    fclose(f);
}

int main(void) {
    snprintf(g_home, sizeof g_home, "/tmp/telemetry-test-%ld",
             (long)getpid());
    char cmd[4600];
    snprintf(cmd, sizeof cmd, "mkdir -p %s", g_home);
    if (system(cmd) != 0) { printf("FAIL: setup\n"); return 1; }
    snprintf(g_requests, sizeof g_requests,
             "%s/permission-requests.log", g_home);

    /* ---- fixture tree ----
     * root/a.txt (5)  root/sub/b.txt (7)  root/sub/deep/c.txt (3)
     * root/link -> a.txt (symlink: counted as other, never
     * followed) */
    char tmpl[512];
    snprintf(tmpl, sizeof tmpl, "%s/tree-XXXXXX", g_home);
    char *made = mkdtemp(tmpl);
    if (!made) { printf("FAIL: fixture mkdtemp\n"); return 1; }
    char p[4400];
    snprintf(p, sizeof p, "%s/sub/deep", made);
    snprintf(cmd, sizeof cmd, "mkdir -p %s", p);
    if (system(cmd) != 0) { printf("FAIL: fixture mkdir\n"); return 1; }
    snprintf(p, sizeof p, "%s/a.txt", made);
    write_file(p, "12345");
    snprintf(p, sizeof p, "%s/sub/b.txt", made);
    write_file(p, "1234567");
    snprintf(p, sizeof p, "%s/sub/deep/c.txt", made);
    write_file(p, "123");
    snprintf(p, sizeof p, "%s/link", made);
    if (symlink("a.txt", p) != 0) {
        printf("FAIL: fixture symlink\n");
        return 1;
    }
    if (!realpath(made, g_root)) {
        printf("FAIL: fixture realpath\n");
        return 1;
    }

    /* ---- fixture PATH dir with one executable ---- */
    snprintf(g_bindir, sizeof g_bindir, "%s/bin", g_home);
    snprintf(cmd, sizeof cmd, "mkdir -p %s", g_bindir);
    if (system(cmd) != 0) { printf("FAIL: fixture bindir\n"); return 1; }
    snprintf(p, sizeof p, "%s/tether-fake-tool", g_bindir);
    write_file(p, "#!/bin/sh\necho fake 1.0\n");
    if (chmod(p, 0755) != 0) { printf("FAIL: fixture chmod\n"); return 1; }

    /* ---- nvidia-smi parser fixtures ---- */
    {
        TetherGpuInfo g[4];
        int n = tether_telemetry_parse_nvidia_smi(
            "NVIDIA GeForce RTX 4070, 12288, 3401, 23\n", g, 4);
        check(n == 1, "gpu parse: one GPU counted");
        check(n == 1 && strcmp(g[0].name, "NVIDIA GeForce RTX 4070") == 0,
              "gpu parse: name read");
        check(n == 1 && g[0].vram_total_mb == 12288 &&
              g[0].vram_used_mb == 3401, "gpu parse: vram read");
        check(n == 1 && g[0].util_percent == 23, "gpu parse: util read");

        n = tether_telemetry_parse_nvidia_smi(
            "NVIDIA A100-SXM4-40GB, 40960, 1024, 0\n"
            "NVIDIA T4, 15360, 0, [N/A]\n", g, 4);
        check(n == 2, "gpu parse: two GPUs counted");
        check(n == 2 && g[1].util_percent == -1,
              "gpu parse: [N/A] util omits the field, keeps the GPU");
        check(n == 2 && g[1].vram_total_mb == 15360,
              "gpu parse: second GPU vram read");

        n = tether_telemetry_parse_nvidia_smi("", g, 4);
        check(n == 0, "gpu parse: empty output counts nothing");
        n = tether_telemetry_parse_nvidia_smi(
            "not a gpu line\n"
            "Name, 123, 456\n"
            "Broken, x, 1, 2\n"
            "Good GPU, 100, 5, 6\n", g, 4);
        check(n == 1 && strcmp(g[0].name, "Good GPU") == 0,
              "gpu parse: garbage lines skipped, good line kept");
        n = tether_telemetry_parse_nvidia_smi(
            "Too, Many, Fields, Here, 5\n", g, 4);
        check(n == 0, "gpu parse: five fields is not the query shape");

        /* Server review regression: a numeric field too large
         * to represent used to wrap into a plausible-looking
         * wrong figure (10^25-1 parsed as 1590897978359414783)
         * and be printed as fact. It now fails the field, so
         * the line is skipped whole like any other bad line. */
        n = tether_telemetry_parse_nvidia_smi(
            "NVIDIA Fake, 9999999999999999999999999, 100, 42\n", g, 4);
        check(n == 0,
              "gpu parse: an overflowing field skips the line, never wraps");
        n = tether_telemetry_parse_nvidia_smi(
            "NVIDIA Big, 9000000000000000000, 100, 42\n", g, 4);
        check(n == 1 && g[0].vram_total_mb == 9000000000000000000LL,
              "gpu parse: a large but representable field still parses");
    }

    /* ---- /proc stat parser fixtures ---- */
    {
        TetherProcStat ps;
        int ok = tether_telemetry_parse_proc_stat(
            "1234 (bash) S 1200 1234 1234 34816 2345 4194304 100 0 0 "
            "0 14 6 0 0 20 0 1 0 500 1000000 500", &ps);
        check(ok == 1, "proc stat: parses");
        check(ok && ps.pid == 1234 && strcmp(ps.name, "bash") == 0,
              "proc stat: pid and comm read");
        check(ok && ps.utime_ticks == 14 && ps.stime_ticks == 6,
              "proc stat: utime/stime at fields 14/15");
        ok = tether_telemetry_parse_proc_stat(
            "77 (Web (Content) Proc) S 1 77 77 0 -1 4194560 200 0 0 "
            "0 30 10 0 0 20 0 8 0 900 2000000 900", &ps);
        check(ok == 1 && strcmp(ps.name, "Web (Content) Proc") == 0 &&
              ps.utime_ticks == 30 && ps.stime_ticks == 10,
              "proc stat: comm with spaces and parens survives");
        check(tether_telemetry_parse_proc_stat("garbage", &ps) == 0,
              "proc stat: garbage refused");
        check(tether_telemetry_parse_proc_stat("1 (x) S 1 2", &ps) == 0,
              "proc stat: truncated line refused");
    }

    /* ---- first_line fixtures ---- */
    {
        char line[256];
        tether_telemetry_first_line("git version 2.45.2\nmore\n",
                                    line, sizeof line);
        check(strcmp(line, "git version 2.45.2") == 0,
              "first_line: takes the first line");
        tether_telemetry_first_line("\n\nPython 3.12.1\r\nextra",
                                    line, sizeof line);
        check(strcmp(line, "Python 3.12.1") == 0,
              "first_line: skips blank lines, trims CR");
        tether_telemetry_first_line("", line, sizeof line);
        check(line[0] == '\0', "first_line: empty stays empty");
    }

    /* ---- PATH resolution ---- */
    {
        const char *old_path = getenv("PATH");
        char saved[2048];
        snprintf(saved, sizeof saved, "%s", old_path ? old_path : "");
        setenv("PATH", g_bindir, 1);
        char found[TETHER_PATH_MAX];
        check(tether_telemetry_find_on_path("tether-fake-tool",
                                            found, sizeof found) == 1 &&
              strcmp(found, p) == 0,
              "path: fixture tool resolves to its full path");
        check(tether_telemetry_find_on_path(
                  "tether-no-such-tool", found, sizeof found) == 0,
              "path: missing tool does not resolve");
        check(tether_telemetry_find_on_path(
                  "../bin/tether-fake-tool", found,
                  sizeof found) == 0,
              "path: a name with a separator is not resolved");
        setenv("PATH", saved, 1);
    }

    /* ---- disk walker against the fixture tree ---- */
    {
        TetherDiskUsage u;
        check(tether_telemetry_disk_walk(g_root, &u) == 1,
              "walk: fixture tree walks");
        check(u.total_bytes == 15, "walk: total bytes 5+7+3");
        check(u.files == 3, "walk: three regular files");
        check(u.dirs == 3, "walk: root, sub, deep");
        check(u.other == 1, "walk: the symlink counts as other");
        check(u.truncated == 0, "walk: uncapped walk not truncated");

        check(tether_telemetry_disk_walk_capped(g_root, 2, 64, &u) == 1 &&
              u.truncated == 1 && u.hit_entry_cap == 1,
              "walk: entry cap truncates and says so");
        check(tether_telemetry_disk_walk_capped(g_root, 100000, 0,
                                                &u) == 1 &&
              u.truncated == 1 && u.hit_depth_cap == 1 &&
              u.dirs == 2 && u.total_bytes == 5,
              "walk: depth cap counts subdirs but does not descend");
        check(tether_telemetry_disk_walk("/nonexistent-xyz", &u) == 0,
              "walk: missing directory refused");
        snprintf(p, sizeof p, "%s/a.txt", g_root);
        check(tether_telemetry_disk_walk(p, &u) == 0,
              "walk: a file is not a directory");
    }

    /* ---- tool layer, always-allow ---- */
    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    cfg.file_root_count = 1;
    snprintf(cfg.file_roots[0], sizeof cfg.file_roots[0], "%.*s",
             (int)sizeof cfg.file_roots[0] - 1, g_root);
    char summary[256];
    char *out = NULL;

    check(tether_telemetry_register() == 5, "register: five tools");
    check(call(&cfg, "no_such_tool", "{}", &out, summary,
               sizeof summary) == -1,
          "dispatch: unknown name is -1");
    free(out); out = NULL;

    int rc = call(&cfg, "system_stats", "{}", &out, summary,
                  sizeof summary);
    check(rc == 0, "system_stats: succeeds in always-allow");
    check(contains(out, "os: "), "system_stats: os line");
    check(contains(out, "uptime_seconds: "),
          "system_stats: uptime line");
    check(contains(out, "cpus: "), "system_stats: cpus line");
    check(contains(out, "cpu_load_percent: "),
          "system_stats: cpu load line");
    check(contains(out, "memory_total_mb: ") &&
          contains(out, "memory_free_mb: "),
          "system_stats: memory lines");
    check(contains(out, "drives:"), "system_stats: drives section");
    check(contains(out, "adapter: "),
          "system_stats: adapter lines (loopback at least)");
    check(contains(out, "gpu: "),
          "system_stats: gpu section present (data or honest "
          "not-available)");
    free(out); out = NULL;

    rc = call(&cfg, "top_processes", "{\"by\":\"cpu\",\"n\":5}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "by: cpu") &&
          contains(out, "pid: "),
          "top_processes: cpu list with rows");
    free(out); out = NULL;
    rc = call(&cfg, "top_processes", "{\"by\":\"memory\",\"n\":3}",
              &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "by: memory"),
          "top_processes: memory list");
    free(out); out = NULL;
    rc = call(&cfg, "top_processes", "{\"by\":\"bogus\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "unknown 'by'"),
          "top_processes: bad by refused before the gate");
    free(out); out = NULL;

    rc = call(&cfg, "toolchain_status", "{}", &out, summary,
              sizeof summary);
    check(rc == 0, "toolchain_status: succeeds in always-allow");
    check(contains(out, "tool: git") && contains(out, "found: yes"),
          "toolchain_status: git found on the bench");
    check(contains(out, "version: git version"),
          "toolchain_status: git version line probed");
    check(contains(out, "tool: msvc") && contains(out, "vswhere"),
          "toolchain_status: msvc section states the vswhere basis");
    free(out); out = NULL;

    char args[4400];
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", g_root);
    rc = call(&cfg, "disk_usage", args, &out, summary,
              sizeof summary);
    check(rc == 0 && contains(out, "total_bytes: 15"),
          "disk_usage: fixture totals through the tool");
    check(rc == 0 && contains(out, "truncated: no"),
          "disk_usage: not truncated");
    free(out); out = NULL;
    rc = call(&cfg, "disk_usage", "{\"path\":\"/etc\"}", &out,
              summary, sizeof summary);
    check(rc == 1 && contains(out, "outside the configured file roots"),
          "disk_usage: outside the roots refused");
    free(out); out = NULL;
    rc = call(&cfg, "disk_usage", "{}", &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "missing required argument"),
          "disk_usage: missing path refused");
    free(out); out = NULL;

    rc = call(&cfg, "list_services", "{}", &out, summary,
              sizeof summary);
#ifdef _WIN32
    check(rc == 0 && contains(out, "count: "),
          "list_services: enumerates on Windows");
#else
    check(rc == 1 && contains(out, "unavailable on this machine"),
          "list_services: honest unavailable off Windows");
#endif
    free(out); out = NULL;

    /* No roots configured: disk_usage refuses everything. */
    TetherConfig noroot;
    make_cfg(&noroot, PERM_ALWAYS_ALLOW);
    rc = call(&noroot, "disk_usage", args, &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "no file roots are configured"),
          "disk_usage: no roots refuses");
    free(out); out = NULL;

    /* ---- tool layer, ask-first: fail closed, recorded ---- */
    TetherConfig ask;
    make_cfg(&ask, PERM_ASK_FIRST);
    ask.file_root_count = 1;
    snprintf(ask.file_roots[0], sizeof ask.file_roots[0], "%.*s",
             (int)sizeof ask.file_roots[0] - 1, g_root);

    rc = call(&ask, "system_stats", "{}", &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: system_stats fails closed");
    free(out); out = NULL;
    rc = call(&ask, "top_processes", "{}", &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: top_processes fails closed");
    free(out); out = NULL;
    rc = call(&ask, "toolchain_status", "{}", &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: toolchain_status fails closed");
    free(out); out = NULL;
    rc = call(&ask, "list_services", "{}", &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: list_services refused at the gate, before "
          "the platform answer");
    free(out); out = NULL;
    rc = call(&ask, "disk_usage", args, &out, summary,
              sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: disk_usage fails closed");
    free(out); out = NULL;

    char *req = read_all(g_requests);
    check(contains(req, "system_stats"),
          "ask-first: system_stats subject recorded");
    check(contains(req, "top_processes"),
          "ask-first: top_processes subject recorded");
    check(contains(req, "toolchain_status"),
          "ask-first: toolchain_status subject recorded");
    check(contains(req, "list_services"),
          "ask-first: list_services subject recorded");
    char subj[4400];
    snprintf(subj, sizeof subj, "disk_usage %s", g_root);
    check(contains(req, subj),
          "ask-first: disk_usage subject carries the canonical path");

    printf("test_telemetry: %d checks, %d failures\n",
           g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
