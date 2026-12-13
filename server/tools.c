/* tools.c - shell_exec, repo_status, machine_status, read_journal.
 *
 * Tool surface notes:
 * - shell_exec is the basic shell JD's ruling calls for, and it is the
 *   only tool gated by the permission model: every other tool here is
 *   read-only.
 * - There is deliberately no delete operation anywhere in this file,
 *   and there will not be one.
 */
#include "tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char TETHER_TOOLS_JSON[] =
    "["
    "{\"name\":\"shell_exec\","
    "\"description\":\"Run a command in the workstation shell and return its combined output and exit code. Governed by the Muse Tether permission model: in ask-first mode the command runs only when a grant pattern matches, otherwise the request is recorded and refused.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"command\":{\"type\":\"string\",\"description\":\"The command line to run.\"},"
    "\"timeout_ms\":{\"type\":\"number\",\"description\":\"Timeout in milliseconds (default 30000, max 120000).\"}"
    "},\"required\":[\"command\"]}},"
    "{\"name\":\"repo_status\","
    "\"description\":\"Report the git branch, current commit, and working-tree changes for a repository directory on this machine. Read-only.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Path of the repository directory.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"machine_status\","
    "\"description\":\"Report this machine's OS, CPU count, memory, disk headroom, and uptime. Read-only.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"read_journal\","
    "\"description\":\"Read the tail of the Muse Tether journal: the append-only log of every call this server has handled. Read-only.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"lines\":{\"type\":\"number\",\"description\":\"How many lines to return (default 50, max 500).\"}"
    "}}}"
    "]";

#define SHELL_OUT_CAP (64 * 1024)

static int tool_shell_exec(TetherConfig *cfg, const Json *args, StrBuf *out) {
    const char *command = json_get_string(args, "command", NULL);
    if (!command || !*command) {
        sb_puts(out, "shell_exec: missing required argument 'command'.");
        return 1;
    }
    double tms = json_get_number(args, "timeout_ms", 30000);
    if (tms < 100) tms = 100;
    if (tms > 120000) tms = 120000;

    if (!tether_permission_check(cfg, command)) {
        sb_printf(out,
                  "Permission not granted. Muse Tether is in ask-first mode and no "
                  "grant pattern in grants.txt matches this command. The request has "
                  "been recorded in permission-requests.log in the Muse Tether data "
                  "directory. The machine's owner can allow it once from the app, or "
                  "allow it forever by adding a matching pattern to grants.txt.\n"
                  "Command: %s", command);
        return 1;
    }

    char *buf = (char *)malloc(SHELL_OUT_CAP + 1);
    if (!buf) {
        sb_puts(out, "shell_exec: out of memory.");
        return 1;
    }
    int truncated = 0;
    int code = tether_run_shell(command, (int)tms, buf, SHELL_OUT_CAP + 1, &truncated);
    if (code == -1) {
        sb_puts(out, "shell_exec: failed to start the shell.");
        free(buf);
        return 1;
    }
    if (code == -2) {
        sb_printf(out, "exit_code: timeout after %d ms\n--- output ---\n%s", (int)tms, buf);
        free(buf);
        return 1;
    }
    sb_printf(out, "exit_code: %d\n--- output ---\n%s", code, buf);
    if (truncated) sb_puts(out, "\n[output truncated at 64 KiB]");
    free(buf);
    return code != 0;
}

static int tool_repo_status(TetherConfig *cfg, const Json *args, StrBuf *out) {
    (void)cfg;
    const char *path = json_get_string(args, "path", NULL);
    if (!path || !*path) {
        sb_puts(out, "repo_status: missing required argument 'path'.");
        return 1;
    }
    char buf[16384];
    int truncated = 0;
    const char *argv_branch[] = { "git", "-C", path, "rev-parse", "--abbrev-ref", "HEAD", NULL };
    int code = tether_run_argv(argv_branch, 10000, buf, sizeof buf, &truncated);
    if (code != 0) {
        sb_printf(out, "repo_status: '%s' is not a readable git repository (git exit %d). %s",
                  path, code, buf);
        return 1;
    }
    char branch[256];
    tether_oneline(branch, sizeof branch, buf, sizeof branch - 1);

    const char *argv_head[] = { "git", "-C", path, "rev-parse", "HEAD", NULL };
    code = tether_run_argv(argv_head, 10000, buf, sizeof buf, &truncated);
    char head[256];
    tether_oneline(head, sizeof head, buf, sizeof head - 1);
    if (code != 0) snprintf(head, sizeof head, "(unknown)");

    const char *argv_status[] = { "git", "-C", path, "status", "--porcelain", NULL };
    code = tether_run_argv(argv_status, 10000, buf, sizeof buf, &truncated);
    int dirty = 0;
    if (code == 0) {
        for (const char *p = buf; *p; p++) if (*p == '\n') dirty++;
        if (buf[0] && buf[strlen(buf) - 1] != '\n') dirty++;
    }
    sb_printf(out, "path: %s\nbranch: %s\ncommit: %s\nchanged_files: %d\n",
              path, branch, head, dirty);
    if (code == 0 && dirty > 0) {
        sb_puts(out, "--- changes (git status --porcelain) ---\n");
        sb_puts(out, buf);
        if (truncated) sb_puts(out, "[change list truncated]\n");
    }
    return 0;
}

static int tool_machine_status(TetherConfig *cfg, const Json *args, StrBuf *out) {
    (void)args;
    char buf[2048];
    tether_machine_status(cfg, buf, sizeof buf);
    sb_puts(out, buf);
    return 0;
}

static int tool_read_journal(TetherConfig *cfg, const Json *args, StrBuf *out) {
    double lines = json_get_number(args, "lines", 50);
    if (lines < 1) lines = 1;
    if (lines > 500) lines = 500;
    size_t cap = 256 * 1024;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        sb_puts(out, "read_journal: out of memory.");
        return 1;
    }
    if (!tether_read_tail(cfg->journal_path, (int)lines, buf, cap)) {
        sb_puts(out, "read_journal: the journal does not exist yet.");
        free(buf);
        return 1;
    }
    sb_puts(out, buf);
    free(buf);
    return 0;
}

int tether_tool_call(TetherConfig *cfg, const char *origin,
                     const char *name, const Json *args,
                     StrBuf *text_out, StrBuf *content_out,
                     char *summary, size_t summary_len) {
    (void)origin;      /* Phase 2 tools use it; the v1 four ignore it */
    (void)content_out; /* capture_screen (Phase 2) is the first user */
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;

    if (strcmp(name, "shell_exec") == 0) {
        const char *cmd = json_get_string(args, "command", "");
        if (summary) tether_oneline(summary, summary_len, cmd, 160);
        return tool_shell_exec(cfg, args, text_out);
    }
    if (strcmp(name, "repo_status") == 0) {
        const char *path = json_get_string(args, "path", "");
        if (summary) tether_oneline(summary, summary_len, path, 160);
        return tool_repo_status(cfg, args, text_out);
    }
    if (strcmp(name, "machine_status") == 0) {
        return tool_machine_status(cfg, args, text_out);
    }
    if (strcmp(name, "read_journal") == 0) {
        return tool_read_journal(cfg, args, text_out);
    }
    return -1;
}
