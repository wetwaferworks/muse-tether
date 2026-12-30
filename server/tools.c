/* tools.c - shell_exec, repo_status, machine_status, read_journal,
 * plus the Phase 2 tool suite's dispatch (filetools.c, screen.c).
 *
 * Tool surface notes:
 * - shell_exec is the basic shell JD's ruling calls for. It is
 *   gated by the permission model, and so is every Phase 2 tool
 *   (list_dir, read_file, write_file, run_build, capture_screen),
 *   each under its own gate subject (docs/PHASE2.md section 2.4).
 *   repo_status, machine_status, and read_journal stay read-only
 *   and ungated.
 * - There is deliberately no delete operation anywhere in this
 *   file, and there will not be one.
 */
#include "tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "filetools.h"
#include "listener.h"
#include "screen.h"
#include "systools.h"
#include "transfer.h"
#include "input.h"
#include "browser.h"
#include "telemetry.h"
#include "console.h"
#include "tasks.h"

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
    "}}},"
    "{\"name\":\"list_dir\","
    "\"description\":\"List the entries of a directory inside one of the configured file roots (names, types, sizes; sorted; capped at 500 entries). Governed by the permission model (gate subject 'list_dir <path>') and confined to the file_root entries in tether.conf; paths outside the roots are refused.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Directory path, inside a configured file root.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"read_file\","
    "\"description\":\"Read a text file inside one of the configured file roots and return its content. Capped at 1 MiB; binary files (containing a NUL byte) are refused plainly. Governed by the permission model (gate subject 'read_file <path>') and confined to the file_root entries in tether.conf.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"File path, inside a configured file root.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"write_file\","
    "\"description\":\"Write text content to a file inside one of the configured file roots (written to a temporary sibling and renamed over the target, so a crash never leaves a torn file; the parent directory must already exist). Governed by the permission model (gate subject 'write_file <path> (<n> bytes)') and confined to the file_root entries in tether.conf. There is no delete operation.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"File path, inside a configured file root.\"},"
    "\"content\":{\"type\":\"string\",\"description\":\"The text content to write.\"}"
    "},\"required\":[\"path\",\"content\"]}},"
    "{\"name\":\"run_build\","
    "\"description\":\"Run one of the named builds the owner configured in tether.conf (build.<name>=<command line>) and return its exit code and combined output (capped at 256 KiB; output returns when the build finishes). Free-form commands are shell_exec's job. Governed by the permission model (gate subject 'run_build <name>').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"name\":{\"type\":\"string\",\"description\":\"The build name from tether.conf.\"},"
    "\"timeout_ms\":{\"type\":\"number\",\"description\":\"Timeout in milliseconds (default 300000, max 600000).\"}"
    "},\"required\":[\"name\"]}},"
    "{\"name\":\"capture_screen\","
    "\"description\":\"Capture the workstation desktop and return it as a PNG image. Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Governed by the permission model (gate subject 'capture_screen').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"list_windows\","
    "\"description\":\"List the visible titled top-level windows on the workstation desktop (window handle, owning pid, class, title). Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Governed by the permission model (gate subject 'list_windows').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"list_processes\","
    "\"description\":\"List the processes running on the workstation (pid, parent pid, thread count, executable name). Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Governed by the permission model (gate subject 'list_processes').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"process_control\","
    "\"description\":\"Start, focus, or stop a program on the workstation. Every action is its own gate subject: 'process_start <path>', 'process_focus <pid>', 'process_stop <pid>'; termination is a gated action class of its own, never folded into a broader grant. Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"action\":{\"type\":\"string\",\"description\":\"One of: start, focus, stop.\"},"
    "\"path\":{\"type\":\"string\",\"description\":\"Program path, required for action start.\"},"
    "\"pid\":{\"type\":\"number\",\"description\":\"Process id, required for actions focus and stop.\"}"
    "},\"required\":[\"action\"]}},"
    "{\"name\":\"clipboard_read\","
    "\"description\":\"Read text from the workstation clipboard (capped at 1 MiB; text only). A data access like a file read: governed by the permission model (gate subject 'clipboard_read'); the content is never journaled, only the fact and size of the read. Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"clipboard_write\","
    "\"description\":\"Place text on the workstation clipboard for the owner to paste (capped at 1 MiB). Governed by the permission model (gate subject 'clipboard_write (<n> bytes)'); the content is never journaled, only its size. Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"text\":{\"type\":\"string\",\"description\":\"The text to place on the clipboard.\"}"
    "},\"required\":[\"text\"]}},"
    "{\"name\":\"gate_status\","
    "\"description\":\"Report the permission posture of this server: the permission mode (ask-first or always-allow) and the state of the Carl allow-all gate (open or closed, and whether it is pattern-scoped), plus the configured file-root count. Read-only and ungated, like machine_status. The gate itself opens and closes only by a deliberate local action on this machine (tether-server carl-gate open|close); no tool can change it.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}"
    "]";

#define SHELL_OUT_CAP (64 * 1024)

static int tool_shell_exec(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out) {
    const char *command = json_get_string(args, "command", NULL);
    if (!command || !*command) {
        sb_puts(out, "shell_exec: missing required argument 'command'.");
        return 1;
    }
    double tms = json_get_number(args, "timeout_ms", 30000);
    if (tms < 100) tms = 100;
    if (tms > 120000) tms = 120000;

    /* The generalized gate (docs/PHASE2.md section 2.4): the
     * subject is the command itself (back-compat with grants.txt),
     * and the recorded request carries the origin as a fourth
     * field so tailnet requests are distinguishable in the log. */
    if (!tether_permission_check_from(cfg, origin, command)) {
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
    /* The listener line the app parses (docs/PHASE2.md section 4):
     * "listener: off", "listener: listening <addr>:<port>",
     * "listener: connected <peer> (awaiting auth)", or
     * "listener: fully connected <peer>". */
    char status[128];
    tether_listener_status(status, sizeof status);
    sb_printf(out, "listener: %s\n", status);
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

/* Result-summary helpers for the journal contract (tools.h):
 * mirror a designed fact-line result, or record fact + size for a
 * content-bearing one. */
static void rsum_mirror(char *rsum, size_t rsum_len, const StrBuf *text) {
    if (rsum && rsum_len)
        tether_oneline(rsum, rsum_len, text->buf ? text->buf : "", 200);
}

static void rsum_fact_size(char *rsum, size_t rsum_len, const char *tool,
                           const StrBuf *text) {
    if (rsum && rsum_len)
        snprintf(rsum, rsum_len, "%s result: %zu bytes (content not journaled)",
                 tool, text->len);
}

int tether_tool_call(TetherConfig *cfg, const char *origin,
                     const char *name, const Json *args,
                     StrBuf *text_out, StrBuf *content_out,
                     char *summary, size_t summary_len,
                     char *result_summary, size_t result_summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (result_summary && result_summary_len) result_summary[0] = '\0';
    if (!name) return -1;

    if (strcmp(name, "shell_exec") == 0) {
        const char *cmd = json_get_string(args, "command", "");
        if (summary) tether_oneline(summary, summary_len, cmd, 160);
        int rc = tool_shell_exec(cfg, origin, args, text_out);
        /* Command output can carry anything the command printed:
         * file contents, secrets, screen text. Fact + size only. */
        rsum_fact_size(result_summary, result_summary_len, "shell_exec",
                       text_out);
        return rc;
    }
    if (strcmp(name, "repo_status") == 0) {
        const char *path = json_get_string(args, "path", "");
        if (summary) tether_oneline(summary, summary_len, path, 160);
        int rc = tool_repo_status(cfg, args, text_out);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "machine_status") == 0) {
        int rc = tool_machine_status(cfg, args, text_out);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "read_journal") == 0) {
        int rc = tool_read_journal(cfg, args, text_out);
        /* The result IS journal text; never journal it again. */
        rsum_fact_size(result_summary, result_summary_len, "read_journal",
                       text_out);
        return rc;
    }
    if (strcmp(name, "gate_status") == 0) {
        char buf[512];
        tether_gate_status_text(cfg, buf, sizeof buf);
        sb_puts(text_out, buf);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return 0;
    }
    if (strcmp(name, "list_dir") == 0) {
        int rc = tether_tool_list_dir(cfg, origin, args, text_out,
                                      summary, summary_len);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "read_file") == 0) {
        int rc = tether_tool_read_file(cfg, origin, args, text_out,
                                       summary, summary_len);
        if (rc == 0) {
            /* The result text is the file's content. The journal
             * records the fact, the canonical path (the arguments
             * summary), and the byte count... never the content
             * (code review 2026-12-13, Finding 1). */
            if (result_summary && result_summary_len)
                snprintf(result_summary, result_summary_len,
                         "read_file %s: %zu bytes read (content not journaled)",
                         summary ? summary : "", text_out->len);
        } else {
            /* Error results are fact lines (path, size, refusal). */
            rsum_mirror(result_summary, result_summary_len, text_out);
        }
        return rc;
    }
    if (strcmp(name, "write_file") == 0) {
        int rc = tether_tool_write_file(cfg, origin, args, text_out,
                                        summary, summary_len);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "run_build") == 0) {
        int rc = tether_tool_run_build(cfg, origin, args, text_out,
                                       summary, summary_len);
        /* Build output is arbitrary program output, like
         * shell_exec's. Fact + size only. */
        rsum_fact_size(result_summary, result_summary_len, "run_build",
                       text_out);
        return rc;
    }
    if (strcmp(name, "capture_screen") == 0) {
        int rc = tether_tool_capture_screen(cfg, origin, text_out,
                                            content_out, summary,
                                            summary_len);
        /* The image travels in content_out, which dispatch never
         * journals; the text result is a fact line (dimensions,
         * byte count, channel). */
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "list_windows") == 0) {
        int rc = tether_tool_list_windows(cfg, origin, text_out,
                                          summary, summary_len);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "list_processes") == 0) {
        int rc = tether_tool_list_processes(cfg, origin, text_out,
                                            summary, summary_len);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "process_control") == 0) {
        int rc = tether_tool_process_control(cfg, origin, args, text_out,
                                             summary, summary_len);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "clipboard_read") == 0) {
        int rc = tether_tool_clipboard_read(cfg, origin, text_out,
                                            content_out, summary,
                                            summary_len);
        /* Content travels in content_out; the text result is
         * fact + size by design (systools.c). */
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    if (strcmp(name, "clipboard_write") == 0) {
        int rc = tether_tool_clipboard_write(cfg, origin, args, text_out,
                                             summary, summary_len);
        rsum_mirror(result_summary, result_summary_len, text_out);
        return rc;
    }
    /* Phase 4 F-06: the transfer tools route to transfer.c,
     * which carries their confine/gate/journal behavior in the
     * same shapes filetools.c uses. Their result texts are
     * audited fact lines (ids, chunk counts, hash prefixes,
     * paths): payload bytes arrive in the arguments, never in a
     * result, so mirroring the one-lined result is safe. */
    {
        int trc = tether_transfer_tool_call(cfg, origin, name, args,
                                            text_out, summary,
                                            summary_len);
        if (trc != -1) {
            rsum_mirror(result_summary, result_summary_len, text_out);
            return trc;
        }
    }
    /* Phase 4 F-01: the input tools route to input.c, which
     * carries their gate, journal, kill-switch, and yield
     * behavior in the same shapes as transfer.c. Their result
     * texts are audited fact lines (coordinates, counts, the
     * key_press chord spec, which is also the gate subject);
     * typed content never appears in a result. */
    {
        int irc = tether_input_tool_call(cfg, origin, name, args,
                                         text_out, summary,
                                         summary_len);
        if (irc != -1) {
            rsum_mirror(result_summary, result_summary_len, text_out);
            return irc;
        }
    }
    /* Phase 4 F-11/F-12/F-13/U-11: the browser tools route to
     * browser.c, which carries their gate subjects, takeover
     * discipline, and journal summaries. Their result texts are
     * audited fact lines (state, profile names, and URLs, which
     * are also the calls' arguments); browser_inspect returns a
     * bounded live snapshot through the CDP layer (title, URL,
     * ready state, text excerpt, interactive elements), never a
     * full page dump. */
    {
        int brc = tether_browser_tool_call(cfg, origin, name, args,
                                           text_out, summary,
                                           summary_len);
        if (brc != -1) {
            rsum_mirror(result_summary, result_summary_len, text_out);
            return brc;
        }
    }
    /* Operator's Toolkit (Scout): the file senses route to
     * filetools.c's fragment, which carries their confine/gate
     * behavior in the same shapes as the tools above. Journal
     * discipline differs per tool: search_files excerpts and
     * tail_file lines are file content, so those two results are
     * journaled as fact + size only, never mirrored; the other
     * six return audited fact lines (paths, sizes, hashes,
     * counts) and mirror like list_dir. */
    {
        int frc = tether_file_tool_call(cfg, origin, name, args,
                                        text_out, summary,
                                        summary_len);
        if (frc != -1) {
            if (strcmp(name, "search_files") == 0 ||
                strcmp(name, "tail_file") == 0)
                rsum_fact_size(result_summary, result_summary_len,
                               name, text_out);
            else
                rsum_mirror(result_summary, result_summary_len,
                            text_out);
            return frc;
        }
    }
    /* Operator's Toolkit (telemetry area): the statistics
     * and census tools route to telemetry.c, which carries
     * their gate subjects and, for disk_usage, the file-root
     * confinement. Their result texts are audited fact lines
     * (figures read from the OS, resolved paths, counts), so
     * mirroring the one-lined result is safe. */
    {
        int tlc = tether_telemetry_tool_call(cfg, origin, name,
                                             args, text_out,
                                             summary, summary_len);
        if (tlc != -1) {
            rsum_mirror(result_summary, result_summary_len,
                        text_out);
            return tlc;
        }
    }
    /* Operator's Toolkit: the console tools route to
     * console.c, which carries their gate subjects,
     * confinement, ownership, and kill-switch behavior.
     * shell_read and job_output results are command output
     * (arbitrary content), so the journal records fact +
     * size, as it does for shell_exec; the other seven
     * results are designed fact lines and mirror. */
    {
        int crc = tether_console_tool_call(cfg, origin, name, args,
                                           text_out, summary,
                                           summary_len);
        if (crc != -1) {
            if (strcmp(name, "shell_read") == 0 ||
                strcmp(name, "job_output") == 0)
                rsum_fact_size(result_summary, result_summary_len,
                               name, text_out);
            else
                rsum_mirror(result_summary, result_summary_len,
                            text_out);
            return crc;
        }
    }
    /* Task system: the five task tools route to tasks.c, which
     * carries their gate subjects and the dispatch discipline.
     * task_get's result IS the task thread (briefs, follow-ups,
     * and answers are payload text, like file contents), so it
     * is journaled as fact + size; the other four return
     * designed fact lines and mirror. */
    {
        int trc2 = tether_tasks_tool_call(cfg, origin, name, args,
                                          text_out, summary,
                                          summary_len);
        if (trc2 != -1) {
            if (strcmp(name, "task_get") == 0)
                rsum_fact_size(result_summary, result_summary_len,
                               name, text_out);
            else
                rsum_mirror(result_summary, result_summary_len,
                            text_out);
            return trc2;
        }
    }
    return -1;
}
