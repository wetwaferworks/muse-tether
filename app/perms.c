/* perms.c - see perms.h. Platform-neutral stdio; the only outside
 * calls are the server core's tether_data_dir / tether_now_utc /
 * tether_oneline, already linked into the app (the same pattern as
 * app/config.c). No Win32, no tether client: re-issuing a call is
 * injected by main.c as a callback, which is also what makes the
 * allow-once flow natively testable with a fake re-issue that can
 * observe grants.txt mid-flow. */

#include "perms.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/core.h"

#define PERMS_FILE_MAX (1024 * 1024)
#define PERMS_MAX_RESOLVED 512
#define PERMS_LINE_BUF 1024

/* ---------- paths and state ---------- */

static char g_requests_path[TETHER_PATH_MAX];
static char g_grants_path[TETHER_PATH_MAX];
static char g_transient_path[TETHER_PATH_MAX];
static char g_resolved_path[TETHER_PATH_MAX];
static char g_conf_path[TETHER_PATH_MAX];
static char g_stop_path[TETHER_PATH_MAX];
static char g_journal_path[TETHER_PATH_MAX];
static int g_ready = 0;

static MtPermEntry g_pending[PERMS_MAX_PENDING];
static int g_pending_count = 0;

static char (*g_resolved)[PERMS_KEY_BUF];
static int g_resolved_count = 0;

static MtPermEntry g_once;
static int g_once_active = 0;

static void join(char *out, size_t out_len, const char *dir, const char *name) {
    /* '/' separators, as in app/config.c: fopen accepts them on
     * Windows as well as POSIX. */
    size_t n = strlen(dir);
    if (n && dir[n - 1] == '/')
        snprintf(out, out_len, "%s%s", dir, name);
    else
        snprintf(out, out_len, "%s/%s", dir, name);
}

void perms_data_path(char *out, size_t out_len, const char *name) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    join(out, out_len, dir, name ? name : "");
}

static void resolve_paths(void) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    join(g_requests_path, sizeof g_requests_path, dir, "permission-requests.log");
    join(g_grants_path, sizeof g_grants_path, dir, "grants.txt");
    join(g_transient_path, sizeof g_transient_path, dir, "grants-transient.txt");
    join(g_resolved_path, sizeof g_resolved_path, dir, "perms-resolved.txt");
    join(g_conf_path, sizeof g_conf_path, dir, "tether.conf");
    join(g_stop_path, sizeof g_stop_path, dir, "tether.stop");
    join(g_journal_path, sizeof g_journal_path, dir, "app.journal");
    g_ready = 1;
}

/* ---------- journal (app.journal, update.c's format) ---------- */

static void perms_journal(const char *text) {
    if (!g_ready) resolve_paths();
    FILE *f = fopen(g_journal_path, "a");
    if (!f) return;
    char now[32];
    tether_now_utc(now, sizeof now);
    char one[1024];
    tether_oneline(one, sizeof one, text, sizeof one - 1);
    fprintf(f, "%s\tperms\t%s\n", now, one);
    fclose(f);
}

static void journalf(const char *kind, const char *detail) {
    char buf[PERMS_KEY_BUF + 256];
    snprintf(buf, sizeof buf, "%s: %s", kind, detail ? detail : "");
    perms_journal(buf);
}

/* ---------- whole-file helpers ---------- */

/* Load a whole text file (NULL when missing/unreadable). */
static char *load_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(PERMS_FILE_MAX + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, PERMS_FILE_MAX, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static int write_file(const char *path, const char *buf, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = (len == 0 || fwrite(buf, 1, len, f) == len);
    fclose(f);
    return ok;
}

/* Append one line (content without newline) to a file, first adding
 * a newline when the existing content does not end with one, so an
 * append can never merge into a previous line. Returns 1 on
 * success. The line itself is written exactly: no trailing spaces,
 * no suffix comment, because the grants matcher tolerates neither. */
static int append_line(const char *path, const char *line) {
    size_t existing_len = 0;
    char *existing = load_file(path, &existing_len);
    int need_nl = (existing && existing_len > 0 &&
                   existing[existing_len - 1] != '\n');
    free(existing);
    FILE *f = fopen(path, "a");
    if (!f) return 0;
    int ok = 1;
    if (need_nl && fputc('\n', f) == EOF) ok = 0;
    if (ok && fputs(line, f) == EOF) ok = 0;
    if (ok && fputc('\n', f) == EOF) ok = 0;
    fclose(f);
    return ok;
}

/* Remove the LAST line whose content (line terminator stripped)
 * equals target exactly, preserving every other byte of the file.
 * Returns 1 when a line was removed. Removing the last occurrence
 * is what keeps a pre-existing identical permanent grant alive:
 * appends land at the end, so ours is the last one. */
static int remove_last_line_equal(const char *path, const char *target) {
    size_t len = 0;
    char *buf = load_file(path, &len);
    if (!buf) return 0;
    size_t tlen = strlen(target);
    size_t best_start = 0, best_end = 0;
    int found = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        size_t content_end = pos;
        if (content_end > start && buf[content_end - 1] == '\r') content_end--;
        if (pos < len) pos++; /* the newline */
        if (content_end - start == tlen &&
            memcmp(buf + start, target, tlen) == 0) {
            best_start = start;
            best_end = pos;
            found = 1;
        }
    }
    if (!found) { free(buf); return 0; }
    /* Splice [best_start, best_end) out, byte-preserving the rest. */
    memmove(buf + best_start, buf + best_end, len - best_end);
    size_t new_len = len - (best_end - best_start);
    int ok = write_file(path, buf, new_len);
    free(buf);
    return ok;
}

/* Remove a file only once it holds nothing (companion cleanup:
 * other entries' lines must never be deleted with it). */
static void remove_file_if_empty(const char *path) {
    size_t len = 0;
    char *buf = load_file(path, &len);
    if (buf && len == 0) remove(path);
    free(buf);
}

/* ---------- parsing (pure) ---------- */

/* The known gated tool classes (docs/PHASE2.md section 2.4, plus
 * the Phase 4 hands classes: F-09 windows/processes and F-10
 * clipboard, from the server-hands crew's landed subjects, plus
 * the Phase 4 F-01 input classes: mouse_move, mouse_click,
 * mouse_scroll, key_press, type_text, from the input crew's
 * landed subjects in docs/integration-phase4-input.md).
 * input_status is ungated and read-only, so it never appears in
 * permission-requests.log and deliberately has no class here. */
static const char *const k_tool_classes[] = {
    "list_dir", "read_file", "write_file",
    "run_build", "capture_screen", "shell_exec",
    "list_windows", "list_processes",
    "process_start", "process_focus", "process_stop",
    "clipboard_read", "clipboard_write",
    "mouse_move", "mouse_click", "mouse_scroll",
    "key_press", "type_text",
};

/* Derive an entry's tool class from its subject: the subject's
 * first token when it is one of the known gated tools, else
 * shell_exec. A shell_exec subject is the command itself and
 * carries no prefix, which is exactly the fall-through case (and
 * the only form a tailnet shell command can take). */
static void derive_tool_class(const char *subject,
                              char *out, size_t out_len) {
    size_t tok = 0;
    while (subject[tok] && subject[tok] != ' ' && subject[tok] != '\t')
        tok++;
    for (size_t i = 0; i < sizeof k_tool_classes / sizeof k_tool_classes[0];
         i++) {
        if (strlen(k_tool_classes[i]) == tok &&
            memcmp(subject, k_tool_classes[i], tok) == 0) {
            snprintf(out, out_len, "%s", k_tool_classes[i]);
            return;
        }
    }
    snprintf(out, out_len, "shell_exec");
}

int perms_parse_line(const char *line, MtPermEntry *out) {
    if (!line || !out) return 0;
    memset(out, 0, sizeof *out);
    /* Strip one trailing line terminator for the key and fields. */
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) len--;
    if (len == 0 || len >= PERMS_KEY_BUF) return 0;

    const char *tab1 = strchr(line, '\t');
    if (!tab1 || (size_t)(tab1 - line) >= PERMS_TS_BUF) return 0;
    const char *tab2 = strchr(tab1 + 1, '\t');
    if (!tab2) return 0;
    /* The status field is exactly "PENDING" (the server's word). */
    if ((size_t)(tab2 - (tab1 + 1)) != 7 ||
        memcmp(tab1 + 1, "PENDING", 7) != 0)
        return 0;
    const char *rest = tab2 + 1;
    size_t rest_len = len - (size_t)(rest - line);
    if (rest_len == 0) return 0;

    /* A third tab marks the Phase 2 four-field form:
     * "<origin>\t<subject>". The legacy three-field form's command
     * can never contain a tab (the server collapses tabs to spaces
     * when recording), so the split is unambiguous. */
    const char *tab3 = strchr(rest, '\t');
    const char *cmd = rest;
    size_t cmd_len = rest_len;
    if (tab3) {
        size_t origin_len = (size_t)(tab3 - rest);
        if (origin_len == 0 || origin_len >= PERMS_ORIGIN_BUF) return 0;
        memcpy(out->origin, rest, origin_len);
        out->origin[origin_len] = '\0';
        cmd = tab3 + 1;
        cmd_len = len - (size_t)(cmd - line);
    } else {
        snprintf(out->origin, sizeof out->origin, "stdio");
    }
    if (cmd_len == 0 || cmd_len >= PERMS_CMD_BUF) return 0;

    memcpy(out->timestamp, line, (size_t)(tab1 - line));
    out->timestamp[tab1 - line] = '\0';
    memcpy(out->command, cmd, cmd_len);
    out->command[cmd_len] = '\0';
    memcpy(out->key, line, len);
    out->key[len] = '\0';
    out->possibly_truncated = (cmd_len == PERMS_RECORDED_CMD_MAX) ? 1 : 0;
    if (tab3)
        derive_tool_class(out->command, out->tool_class,
                          sizeof out->tool_class);
    else
        snprintf(out->tool_class, sizeof out->tool_class, "shell_exec");
    return 1;
}

/* Split a write_file subject ("write_file <path> (<n> bytes)",
 * docs/PHASE2.md section 2.4) into its path and byte count, for
 * the prompt card. Returns 1 only when the subject has exactly
 * that shape; the card falls back to the raw subject otherwise. */
static int write_file_subject_parts(const char *subject,
                                    char *path, size_t path_len,
                                    char *bytes, size_t bytes_len) {
    const char prefix[] = "write_file ";
    size_t plen = sizeof prefix - 1;
    if (strncmp(subject, prefix, plen) != 0) return 0;
    const char *rest = subject + plen;
    /* Find the last " (" whose tail is "<digits> bytes)" at the
     * very end of the subject. */
    const char *found = NULL;
    for (const char *p = rest; (p = strstr(p, " (")) != NULL; p++) {
        const char *num = p + 2;
        const char *q = num;
        while (*q >= '0' && *q <= '9') q++;
        if (q > num && strcmp(q, " bytes)") == 0) found = p;
    }
    if (!found || found == rest) return 0;
    size_t n = (size_t)(found - rest);
    if (n >= path_len) return 0;
    memcpy(path, rest, n);
    path[n] = '\0';
    const char *num = found + 2;
    size_t bn = strlen(num) - strlen(" bytes)");
    if (bn == 0 || bn >= bytes_len) return 0;
    memcpy(bytes, num, bn);
    bytes[bn] = '\0';
    return 1;
}

/* Extract "<n>" from a trailing " (<n> chars)" in a subject (the
 * type_text form, F-01: the subject carries the character count
 * only, never any of the typed content). Returns 1 only when the
 * tail has exactly that shape. */
static int subject_char_count(const char *subject,
                              char *chars, size_t chars_len) {
    size_t len = strlen(subject);
    const char tail[] = " chars)";
    size_t tlen = sizeof tail - 1;
    if (len <= tlen || strcmp(subject + len - tlen, tail) != 0) return 0;
    const char *open = strrchr(subject, '(');
    if (!open || open == subject) return 0;
    const char *num = open + 1;
    const char *end = subject + len - tlen;
    if (end <= num) return 0;
    for (const char *q = num; q < end; q++)
        if (*q < '0' || *q > '9') return 0;
    size_t bn = (size_t)(end - num);
    if (bn >= chars_len) return 0;
    memcpy(chars, num, bn);
    chars[bn] = '\0';
    return 1;
}

/* Extract "<n>" from a trailing " (<n> bytes)" in a subject (the
 * clipboard_write form, mirroring write_file's recorded shape).
 * Returns 1 only when the tail has exactly that shape. */
static int subject_byte_count(const char *subject,
                              char *bytes, size_t bytes_len) {
    size_t len = strlen(subject);
    const char tail[] = " bytes)";
    size_t tlen = sizeof tail - 1;
    if (len <= tlen || strcmp(subject + len - tlen, tail) != 0) return 0;
    const char *open = strrchr(subject, '(');
    if (!open || open == subject) return 0;
    const char *num = open + 1;
    const char *end = subject + len - tlen;
    if (end <= num) return 0;
    for (const char *q = num; q < end; q++)
        if (*q < '0' || *q > '9') return 0;
    size_t bn = (size_t)(end - num);
    if (bn >= bytes_len) return 0;
    memcpy(bytes, num, bn);
    bytes[bn] = '\0';
    return 1;
}

void perms_format_prompt(const MtPermEntry *entry, char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    if (!entry) { snprintf(out, out_len, "Permission requested"); return; }
    const char *origin = entry->origin[0] ? entry->origin : "stdio";
    const char *tool_class =
        entry->tool_class[0] ? entry->tool_class : "shell_exec";
    int n = snprintf(out, out_len,
        "Permission requested at %s\n"
        "Tool: %s\n"
        "Class: %s\n"
        "Connection (origin): %s\n",
        entry->timestamp, tool_class, tool_class, origin);
    if (n < 0 || (size_t)n >= out_len) return;
    size_t used = (size_t)n;
    /* Append-or-stop helper: keeps `used` honest on truncation. */
#define PERMS_APPEND(...) do { \
        int m = snprintf(out + used, out_len - used, __VA_ARGS__); \
        if (m < 0 || (size_t)m >= out_len - used) return; \
        used += (size_t)m; \
    } while (0)
    if (strcmp(origin, "tailnet") == 0)
        PERMS_APPEND("This call arrived over the tailnet.\n");
    if (strcmp(tool_class, "capture_screen") == 0)
        PERMS_APPEND("A screenshot was requested, by the '%s' "
                     "connection.\n", origin);
    if (strcmp(tool_class, "list_windows") == 0)
        PERMS_APPEND("A list of the windows open on this machine "
                     "was requested, by the '%s' connection.\n", origin);
    if (strcmp(tool_class, "list_processes") == 0)
        PERMS_APPEND("A list of the processes running on this "
                     "machine was requested, by the '%s' "
                     "connection.\n", origin);
    if (strcmp(tool_class, "process_start") == 0)
        PERMS_APPEND("Starting a program was requested; the "
                     "subject names the program path to start.\n");
    if (strcmp(tool_class, "process_focus") == 0)
        PERMS_APPEND("Bringing a process window to the front was "
                     "requested; the subject names the process "
                     "id.\n");
    if (strcmp(tool_class, "process_stop") == 0)
        PERMS_APPEND("Stopping a process was requested; the "
                     "subject names the process id.\n");
    if (strcmp(tool_class, "clipboard_read") == 0)
        PERMS_APPEND("Reading this machine's clipboard was "
                     "requested, by the '%s' connection.\n", origin);
    if (strcmp(tool_class, "clipboard_write") == 0) {
        char bytes[32];
        if (subject_byte_count(entry->command, bytes, sizeof bytes))
            PERMS_APPEND("Writing to this machine's clipboard was "
                         "requested. Byte count recorded in the "
                         "subject: %s bytes.\n", bytes);
        else
            PERMS_APPEND("Writing to this machine's clipboard was "
                         "requested.\n");
    }
    if (strcmp(tool_class, "mouse_move") == 0)
        PERMS_APPEND("Moving this machine's mouse pointer was "
                     "requested, by the '%s' connection. The "
                     "subject is the tool name only; the target "
                     "coordinates ride the server's journal "
                     "summary, not this subject.\n", origin);
    if (strcmp(tool_class, "mouse_click") == 0)
        PERMS_APPEND("Clicking a mouse button on this machine was "
                     "requested, by the '%s' connection. The "
                     "subject is the tool name only; which button "
                     "rides the server's journal summary, not "
                     "this subject.\n", origin);
    if (strcmp(tool_class, "mouse_scroll") == 0)
        PERMS_APPEND("Scrolling this machine's mouse wheel was "
                     "requested, by the '%s' connection. The "
                     "subject is the tool name only; the scroll "
                     "amount rides the server's journal summary, "
                     "not this subject.\n", origin);
    if (strcmp(tool_class, "key_press") == 0)
        PERMS_APPEND("Pressing a key chord on this machine was "
                     "requested; the subject names the chord "
                     "(named keys only, for example ctrl+alt+tab), "
                     "never typed text.\n");
    if (strcmp(tool_class, "type_text") == 0) {
        char chars[32];
        if (subject_char_count(entry->command, chars, sizeof chars))
            PERMS_APPEND("Typing text into the focused window on "
                         "this machine was requested. Character "
                         "count recorded in the subject: %s "
                         "characters. The typed content itself is "
                         "never recorded: not in this subject, not "
                         "in the journal, not anywhere in this "
                         "card.\n", chars);
        else
            PERMS_APPEND("Typing text into the focused window on "
                         "this machine was requested. The typed "
                         "content itself is never recorded.\n");
    }
    if (strcmp(tool_class, "write_file") == 0) {
        char path[PERMS_CMD_BUF];
        char bytes[32];
        if (write_file_subject_parts(entry->command, path, sizeof path,
                                     bytes, sizeof bytes))
            PERMS_APPEND("This write_file request would write the "
                         "file at path: %s\n"
                         "Byte count recorded in the subject: %s "
                         "bytes.\n", path, bytes);
    }
    PERMS_APPEND(
        "Command / subject (the recorded argument summary), as "
        "recorded:\n%s\n"
        "\n"
        "This command is shown exactly as recorded in "
        "permission-requests.log. The server records a refused "
        "command collapsed onto one line (newlines and tabs become "
        "spaces) and capped at %d characters, so the recorded form "
        "may not be the exact original command.",
        entry->command, PERMS_RECORDED_CMD_MAX);
    if (entry->possibly_truncated) {
        PERMS_APPEND(
            "\nThis recorded command is %d characters long, the "
            "recording cap, so it was probably truncated: allowing "
            "it runs the recorded (possibly incomplete) command, "
            "not the original.",
            PERMS_RECORDED_CMD_MAX);
    }
#undef PERMS_APPEND
}

int perms_parse_listener_line(const char *machine_status_text,
                              char *out, size_t out_len) {
    if (!machine_status_text || !out || out_len == 0) return 0;
    out[0] = '\0';
    const char prefix[] = "listener:";
    size_t plen = sizeof prefix - 1;
    const char *p = machine_status_text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
        if (line_len > plen && memcmp(p, prefix, plen) == 0) {
            const char *v = p + plen;
            const char *end = p + line_len;
            while (v < end && (*v == ' ' || *v == '\t')) v++;
            while (end > v && (end[-1] == '\r' || end[-1] == ' ' ||
                               end[-1] == '\t'))
                end--;
            if (end > v) {
                size_t n = (size_t)(end - v);
                if (n >= out_len) return 0; /* would not be the
                                             * whole value: say
                                             * nothing, don't guess */
                memcpy(out, v, n);
                out[n] = '\0';
                return 1;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    return 0;
}

int perms_command_grantable(const char *command, char *why, size_t why_len) {
    const char *reason = NULL;
    if (!command || !*command) {
        reason = "the recorded command is empty";
    } else if (command[0] == '#') {
        reason = "the recorded command starts with '#', which "
                 "grants.txt reads as a comment, so an exact grant "
                 "for it can never match";
    } else if (command[0] == ' ' || command[0] == '\t') {
        reason = "the recorded command starts with whitespace, "
                 "which the grants matcher skips, so an exact grant "
                 "for it can never match it exactly";
    } else if (command[strlen(command) - 1] == '*') {
        reason = "the recorded command ends with '*', which the "
                 "grants matcher reads as a prefix pattern, broader "
                 "than an exact grant; refusing to write a broader "
                 "grant than the card promises";
    }
    if (!reason) return 1;
    if (why && why_len) snprintf(why, why_len, "%s", reason);
    return 0;
}

int perms_pattern_valid(const char *pattern, char *why, size_t why_len) {
    const char *reason = NULL;
    if (!pattern || !*pattern) {
        reason = "the pattern is empty";
    } else if (strchr(pattern, '\n') || strchr(pattern, '\r')) {
        reason = "the pattern must be one line";
    } else {
        const char *star = strchr(pattern, '*');
        if (star && star != pattern + strlen(pattern) - 1)
            reason = "'*' is only the server's prefix form as the "
                     "final character of a pattern";
        else if (pattern[0] == '#')
            reason = "a pattern starting with '#' would be read "
                     "as a comment in grants.txt and never match";
        else if (pattern[0] == ' ' || pattern[0] == '\t')
            reason = "a pattern must not start with whitespace; "
                     "the grants matcher skips it";
    }
    if (!reason) return 1;
    if (why && why_len) snprintf(why, why_len, "%s", reason);
    return 0;
}

/* ---------- resolved set (app-side state only) ---------- */

static int is_resolved(const char *key) {
    for (int i = 0; i < g_resolved_count; i++)
        if (strcmp(g_resolved[i], key) == 0) return 1;
    return 0;
}

static void load_resolved(void) {
    free(g_resolved);
    g_resolved = NULL;
    g_resolved_count = 0;
    FILE *f = fopen(g_resolved_path, "r");
    if (!f) return;
    g_resolved = (char (*)[PERMS_KEY_BUF])calloc(PERMS_MAX_RESOLVED, PERMS_KEY_BUF);
    if (!g_resolved) { fclose(f); return; }
    char line[PERMS_KEY_BUF + 2];
    while (g_resolved_count < PERMS_MAX_RESOLVED &&
           fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0]) continue;
        size_t kn = strlen(line);
        if (kn >= PERMS_KEY_BUF) continue; /* not a key this app wrote */
        memcpy(g_resolved[g_resolved_count], line, kn + 1);
        g_resolved_count++;
    }
    fclose(f);
}

/* Remember an entry as resolved: persist its key, drop it from the
 * pending list. App-side state only; the server never reads it. */
static int mark_resolved(const MtPermEntry *entry) {
    int persisted = append_line(g_resolved_path, entry->key);
    if (persisted && !is_resolved(entry->key) &&
        g_resolved_count < PERMS_MAX_RESOLVED) {
        if (!g_resolved)
            g_resolved = (char (*)[PERMS_KEY_BUF])calloc(PERMS_MAX_RESOLVED,
                                                         PERMS_KEY_BUF);
        if (g_resolved) {
            snprintf(g_resolved[g_resolved_count], PERMS_KEY_BUF,
                     "%s", entry->key);
            g_resolved_count++;
        }
    }
    for (int i = 0; i < g_pending_count; i++) {
        if (strcmp(g_pending[i].key, entry->key) == 0) {
            memmove(&g_pending[i], &g_pending[i + 1],
                    sizeof(MtPermEntry) * (size_t)(g_pending_count - i - 1));
            g_pending_count--;
            break;
        }
    }
    return persisted;
}

/* ---------- lifecycle and polling ---------- */

int perms_sweep_transient(void) {
    if (!g_ready) resolve_paths();
    size_t len = 0;
    char *buf = load_file(g_transient_path, &len);
    if (!buf) return 0;
    int swept = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        size_t content_end = pos;
        if (content_end > start && buf[content_end - 1] == '\r') content_end--;
        if (pos < len) pos++;
        if (content_end > start) {
            char line[PERMS_CMD_BUF];
            size_t n = content_end - start;
            if (n >= sizeof line) n = sizeof line - 1;
            memcpy(line, buf + start, n);
            line[n] = '\0';
            if (remove_last_line_equal(g_grants_path, line)) swept++;
        }
    }
    free(buf);
    remove(g_transient_path);
    if (swept > 0) {
        char msg[128];
        snprintf(msg, sizeof msg,
                 "startup sweep removed %d transient allow-once "
                 "grant line(s) left by a previous run", swept);
        perms_journal(msg);
    }
    return swept;
}

int perms_init(void) {
    resolve_paths();
    g_pending_count = 0;
    g_once_active = 0;
    perms_sweep_transient();
    load_resolved();
    return 1;
}

int perms_poll(void) {
    if (!g_ready) perms_init();
    FILE *f = fopen(g_requests_path, "r");
    if (!f) return 0;
    int added = 0;
    char line[PERMS_LINE_BUF];
    while (fgets(line, sizeof line, f)) {
        /* A line longer than the buffer cannot be a server record
         * (the server's maximum is well under it): skip its rest
         * and the line itself. */
        size_t n = strlen(line);
        if (n > 0 && line[n - 1] != '\n' && !feof(f)) {
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') { }
            continue;
        }
        MtPermEntry e;
        if (!perms_parse_line(line, &e)) continue;
        if (is_resolved(e.key)) continue;
        int dup = 0;
        for (int i = 0; i < g_pending_count; i++)
            if (strcmp(g_pending[i].key, e.key) == 0) { dup = 1; break; }
        if (dup) continue;
        if (g_pending_count >= PERMS_MAX_PENDING) continue;
        g_pending[g_pending_count++] = e;
        added++;
    }
    fclose(f);
    return added;
}

int perms_pending_count(void) {
    return g_pending_count;
}

const MtPermEntry *perms_pending_at(int index) {
    if (index < 0 || index >= g_pending_count) return NULL;
    return &g_pending[index];
}

/* ---------- allow once ---------- */

int perms_allow_once_begin(const MtPermEntry *entry,
                           MtPermsReissueFn reissue, void *ctx) {
    if (!g_ready) perms_init();
    if (!entry || !reissue) return 0;
    if (g_once_active) {
        journalf("allow-once refused (another allow-once is already "
                 "in flight)", entry->command);
        return 0;
    }
    char why[256];
    if (!perms_command_grantable(entry->command, why, sizeof why)) {
        char msg[PERMS_CMD_BUF + 512];
        snprintf(msg, sizeof msg,
                 "allow-once refused for a recorded command that "
                 "cannot be granted exactly (%s): %s", why, entry->command);
        perms_journal(msg);
        return 0;
    }
    /* Companion FIRST: if the process dies after the grants append
     * but before the removal, the startup sweep still knows this
     * line is transient. */
    if (!append_line(g_transient_path, entry->command)) {
        journalf("allow-once failed: could not write the transient "
                 "companion file; nothing was granted for",
                 entry->command);
        return 0;
    }
    if (!append_line(g_grants_path, entry->command)) {
        remove_last_line_equal(g_transient_path, entry->command);
        remove_file_if_empty(g_transient_path);
        journalf("allow-once failed: could not append to grants.txt; "
                 "nothing was granted for", entry->command);
        return 0;
    }
    journalf("allow-once: transient exact-match grant written, "
             "re-issuing the recorded command", entry->command);
    if (reissue(entry->command, ctx) != 0) {
        /* The call never started: roll the transient grant back
         * now rather than leaving it for the sweep. */
        remove_last_line_equal(g_grants_path, entry->command);
        remove_last_line_equal(g_transient_path, entry->command);
        remove_file_if_empty(g_transient_path);
        journalf("allow-once rolled back: the re-issued call could "
                 "not start, transient grant removed for",
                 entry->command);
        return 0;
    }
    g_once = *entry;
    g_once_active = 1;
    return 1;
}

int perms_allow_once_finish(const MtPermEntry *entry) {
    if (!g_ready) perms_init();
    if (!entry) return 0;
    if (g_once_active && strcmp(g_once.key, entry->key) != 0) return 0;
    int removed = remove_last_line_equal(g_grants_path, entry->command);
    remove_last_line_equal(g_transient_path, entry->command);
    remove_file_if_empty(g_transient_path);
    if (g_once_active) g_once_active = 0;
    if (removed) {
        journalf("allow-once complete: transient grant removed for",
                 entry->command);
        mark_resolved(entry);
    }
    return removed;
}

int perms_allow_once_in_flight(void) {
    return g_once_active;
}

/* ---------- allow once, grant without re-issue (Phase 2) ---------- */

int perms_allow_once_grant(const MtPermEntry *entry) {
    if (!g_ready) perms_init();
    if (!entry) return 0;
    /* Grantability applies to the subject exactly as to a command:
     * a subject that cannot be granted exactly is refused
     * fail-closed, with the reason journaled. */
    char why[256];
    if (!perms_command_grantable(entry->command, why, sizeof why)) {
        char msg[PERMS_CMD_BUF + 512];
        snprintf(msg, sizeof msg,
                 "allow-once (grant only) refused for a recorded "
                 "subject that cannot be granted exactly (%s): %s",
                 why, entry->command);
        perms_journal(msg);
        return 0;
    }
    /* Same transient mechanics as perms_allow_once_begin, companion
     * FIRST, so a crash after the grants append is still swept on
     * startup. No re-issue follows: the app did not originate this
     * call and cannot re-issue it (for write_file it never sees the
     * content; for tailnet calls the caller is remote). The grant
     * therefore STAYS in grants.txt until the existing sweep paths
     * remove it (the startup sweep at the latest), which is what
     * leaves the caller's retry able to pass the gate exactly
     * once in substance: one exact-subject line, nothing broader. */
    if (!append_line(g_transient_path, entry->command)) {
        journalf("allow-once (grant only) failed: could not write "
                 "the transient companion file; nothing was granted "
                 "for", entry->command);
        return 0;
    }
    if (!append_line(g_grants_path, entry->command)) {
        remove_last_line_equal(g_transient_path, entry->command);
        remove_file_if_empty(g_transient_path);
        journalf("allow-once (grant only) failed: could not append "
                 "to grants.txt; nothing was granted for",
                 entry->command);
        return 0;
    }
    journalf("allow-once (grant only, no re-issue): transient "
             "exact-match grant written; granted once, the caller "
             "may retry now; the app did not re-issue this call, "
             "and the transient grant is removed by the usual sweep "
             "(next startup at the latest)", entry->command);
    mark_resolved(entry);
    return 1;
}

/* ---------- allow forever and deny ---------- */

int perms_allow_forever(const MtPermEntry *entry, const char *pattern) {
    if (!g_ready) perms_init();
    if (!entry || !pattern) return 0;
    char why[256];
    if (!perms_pattern_valid(pattern, why, sizeof why)) {
        char msg[PERMS_CMD_BUF + 512];
        snprintf(msg, sizeof msg,
                 "allow-forever refused (%s); pattern not written: %s",
                 why, pattern);
        perms_journal(msg);
        return 0;
    }
    if (!append_line(g_grants_path, pattern)) {
        journalf("allow-forever failed: could not append to "
                 "grants.txt; pattern not written", pattern);
        return 0;
    }
    journalf("allow-forever: permanent grant pattern written to "
             "grants.txt", pattern);
    mark_resolved(entry);
    return 1;
}

int perms_allow_forever_default(const MtPermEntry *entry) {
    if (!entry) return 0;
    /* The one-click grant: the entry's own recorded subject is
     * the pattern, exactly what the retired arm-and-Enter flow
     * prefilled. All validation and journaling are
     * perms_allow_forever's. */
    return perms_allow_forever(entry, entry->command);
}

MtPermsForeverPlan perms_forever_plan(const MtPermEntry *entry) {
    if (entry && strcmp(entry->origin, "stdio") == 0 &&
        strcmp(entry->tool_class, "shell_exec") == 0)
        return PERMS_FOREVER_REISSUE;
    return PERMS_FOREVER_CALLER_RETRY;
}

void perms_grant_outcome(const MtPermEntry *entry, int forever,
                         char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    /* Why nothing was re-run, stated for the call's actual
     * origin: a tailnet caller is remote; a local non-shell
     * call is one the app never sent (and for classes like
     * write_file it never holds the arguments). */
    const char *why_not_rerun =
        (entry && strcmp(entry->origin, "tailnet") == 0)
            ? "the app cannot re-send a call that arrived over "
              "the tailnet"
            : "the app did not send this call and cannot "
              "re-send it";
    const char *subject = entry ? entry->command : "";
    if (forever) {
        snprintf(out, out_len,
                 "allowed forever. Nothing was re-run from here: "
                 "%s, so the grant covers the caller's next try "
                 "of this same call, and that try will be "
                 "allowed. The permanent grant in grants.txt "
                 "is: `%s`",
                 why_not_rerun, subject);
    } else {
        snprintf(out, out_len,
                 "granted once. Nothing was re-run from here: "
                 "%s, so the grant covers the caller's next try "
                 "of this same call, and that try will be "
                 "allowed. This one-time grant is cleared when "
                 "the app restarts; a retry after that will ask "
                 "again. The grant is: `%s`",
                 why_not_rerun, subject);
    }
}

int perms_deny(const MtPermEntry *entry) {
    if (!g_ready) perms_init();
    if (!entry) return 0;
    /* Nothing is written to grants.txt: the refusal stands. */
    journalf("denied by the owner; nothing written to grants.txt; "
             "request dismissed", entry->command);
    return mark_resolved(entry);
}

/* ---------- mode switch ---------- */

int perms_get_mode(char *out, size_t out_len) {
    if (!g_ready) resolve_paths();
    if (!out || out_len == 0) return 0;
    snprintf(out, out_len, "%s", PERMS_MODE_ASK_FIRST);
    FILE *f = fopen(g_conf_path, "r");
    if (!f) return 0;
    int found = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        if ((size_t)(eq - line) != 15 ||
            memcmp(line, "permission_mode", 15) != 0)
            continue;
        /* The server's semantics: skip leading spaces/tabs in the
         * value, strip CR/LF only, compare exactly. */
        char *val = eq + 1;
        while (*val == ' ' || *val == '\t') val++;
        val[strcspn(val, "\r\n")] = '\0';
        if (strcmp(val, PERMS_MODE_ALWAYS_ALLOW) == 0) {
            snprintf(out, out_len, "%s", PERMS_MODE_ALWAYS_ALLOW);
            found = 1;
        } else if (strcmp(val, PERMS_MODE_ASK_FIRST) == 0) {
            snprintf(out, out_len, "%s", PERMS_MODE_ASK_FIRST);
            found = 1;
        }
        break; /* the first permission_mode line is the one read */
    }
    fclose(f);
    return found;
}

int perms_set_mode(const char *mode) {
    if (!g_ready) resolve_paths();
    if (!mode ||
        (strcmp(mode, PERMS_MODE_ASK_FIRST) != 0 &&
         strcmp(mode, PERMS_MODE_ALWAYS_ALLOW) != 0)) {
        perms_journal("mode change refused: the value was not "
                      "exactly ask-first or always-allow; "
                      "tether.conf unchanged");
        return 0;
    }
    size_t len = 0;
    char *buf = load_file(g_conf_path, &len);
    FILE *f = fopen(g_conf_path, "wb");
    if (!f) { free(buf); return 0; }
    if (!buf) {
        /* Mirror the server's own starter config (server/core.c). */
        fputs("# Muse Tether configuration. One key=value per line.\n"
              "# permission_mode: ask-first (default) or always-allow.\n"
              "# ask-first runs a shell command only when a pattern in\n"
              "# grants.txt matches it; anything else is recorded in\n"
              "# permission-requests.log and refused. always-allow is\n"
              "# the owner's own trust choice: every command runs.\n",
              f);
    }
    int written = 0;
    if (buf) {
        size_t pos = 0;
        while (pos < len) {
            size_t start = pos;
            while (pos < len && buf[pos] != '\n') pos++;
            size_t content_end = pos;
            if (content_end > start && buf[content_end - 1] == '\r')
                content_end--;
            if (pos < len) pos++;
            int is_mode = (content_end - start >= 16) &&
                          memcmp(buf + start, "permission_mode=", 16) == 0;
            if (is_mode && !written) {
                fprintf(f, "permission_mode=%s\n", mode);
                written = 1;
            } else if (is_mode && written) {
                /* drop later duplicates, as app/config.c does */
            } else {
                fwrite(buf + start, 1, pos - start, f);
            }
        }
    }
    if (!written) fprintf(f, "permission_mode=%s\n", mode);
    fclose(f);
    free(buf);
    char msg[128];
    snprintf(msg, sizeof msg,
             "permission_mode written to tether.conf: %s (takes "
             "effect on the server's next start / next Connect)", mode);
    perms_journal(msg);
    return 1;
}

/* ---------- kill switch ---------- */

int perms_engage_kill_switch(void) {
    if (!g_ready) resolve_paths();
    FILE *f = fopen(g_stop_path, "w");
    if (!f) {
        perms_journal("kill switch FAILED: tether.stop could not "
                      "be created in the data directory");
        return 0;
    }
    char now[32];
    tether_now_utc(now, sizeof now);
    fprintf(f, "Muse Tether kill switch engaged from the app at %s.\n"
               "The tether server exits before handling its next "
               "request while this file exists.\n"
               "To clear it, delete this file by hand; the app "
               "deliberately has no button for that.\n", now);
    fclose(f);
    perms_journal("kill switch engaged: tether.stop created in the "
                  "data directory; the server will exit before its "
                  "next request; removing tether.stop is manual");
    return 1;
}
