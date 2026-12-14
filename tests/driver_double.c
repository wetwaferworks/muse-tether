#define _POSIX_C_SOURCE 200809L
/* driver_double.c - the scripted driver test double
 * (docs/CHAT-SPAN.md sections 5.4, 7.2). A pure-C program that
 * answers turns with canned, clearly-labeled TEST DATA. It is
 * not a Muse, holds no model, and every reply it produces says
 * so in its own text.
 *
 * Modes (argv: --mode <name>):
 *   tool         btp oneshot: one machine_status tool_call, then a
 *                reply quoting the tool result's first line
 *   shell        btp oneshot: one shell_exec tool_call for the
 *                fixed command "echo tether-gate-ok", then a reply
 *                quoting the result and its is_error flag
 *   plain        plain oneshot: read stdin to EOF, reply with a
 *                labeled line plus the stdin's first line and any
 *                [attached images] listing it carried
 *   slow         plain oneshot: print a partial line, flush, then
 *                sleep (for chat/stop tests); writes its pid to
 *                $DOUBLE_PIDFILE when set
 *   session      btp session: answer every turn frame on the same
 *                process, quoting a per-process turn count, its
 *                pid, and the first line of the turn's text
 *   images-btp   btp oneshot: reply naming the image blocks the
 *                turn frame carried (name and decoded size are
 *                the harness's job to check on disk; the double
 *                reports the base64 length it received)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *read_line(FILE *f) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, f);
    if (n < 0) { free(line); return NULL; }
    while (n > 0 && (line[n-1] == '\n' || line[n-1] == '\r')) line[--n] = '\0';
    return line;
}

static void json_escape_print(const char *s) {
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') fputs("\\\"", stdout);
        else if (c == '\\') fputs("\\\\", stdout);
        else if (c == '\n') fputs("\\n", stdout);
        else if (c == '\r') fputs("\\r", stdout);
        else if (c == '\t') fputs("\\t", stdout);
        else if (c < 0x20) printf("\\u%04x", c);
        else putchar(c);
    }
}

static void emit_reply(const char *text) {
    fputs("{\"type\":\"reply\",\"text\":\"", stdout);
    json_escape_print(text);
    fputs("\"}\n", stdout);
    fflush(stdout);
}

static void emit_final(int code) {
    printf("{\"type\":\"final\",\"exit_code\":%d}\n", code);
    fflush(stdout);
}

/* Extract a string field's raw (still-escaped) value span from a
 * flat JSON line: returns malloc'd copy of the escaped contents. */
static char *field_span(const char *line, const char *field) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":\"", field);
    const char *p = strstr(line, pat);
    if (!p) return NULL;
    p += strlen(pat);
    const char *e = p;
    while (*e && !(*e == '"' && (e == p || e[-1] != '\\'))) e++;
    return strndup(p, (size_t)(e - p));
}

/* Unescape the first line (up to an escaped \n) of an escaped span. */
static void unescape_first_line(const char *span, char *out, size_t out_len) {
    size_t w = 0;
    for (size_t i = 0; span[i] && w + 1 < out_len; i++) {
        if (span[i] == '\\' && span[i+1]) {
            char c = span[i+1];
            if (c == 'n') break; /* first line ends here */
            if (c == 't') { out[w++] = '\t'; i++; continue; }
            if (c == 'r') { i++; continue; }
            out[w++] = c;
            i++;
            continue;
        }
        out[w++] = span[i];
    }
    out[w] = '\0';
}

static int mode_tool(void) {
    char *turn = read_line(stdin);
    if (!turn) return 1;
    free(turn);
    fputs("{\"type\":\"tool_call\",\"call_id\":\"t1\",\"tool\":\"machine_status\",\"arguments\":{}}\n", stdout);
    fflush(stdout);
    char *res = read_line(stdin);
    if (!res) return 1;
    char *text = field_span(res, "text");
    char first[256];
    unescape_first_line(text ? text : "", first, sizeof first);
    char reply[512];
    snprintf(reply, sizeof reply,
             "TEST DATA (scripted driver double, not a Muse): machine_status first line: %s",
             first);
    emit_reply(reply);
    emit_final(0);
    free(text);
    free(res);
    return 0;
}

static int mode_shell(void) {
    char *turn = read_line(stdin);
    if (!turn) return 1;
    free(turn);
    fputs("{\"type\":\"tool_call\",\"call_id\":\"t1\",\"tool\":\"shell_exec\",\"arguments\":{\"command\":\"echo tether-gate-ok\"}}\n", stdout);
    fflush(stdout);
    char *res = read_line(stdin);
    if (!res) return 1;
    int is_error = strstr(res, "\"is_error\":true") != NULL;
    char *text = field_span(res, "text");
    char flat[1024];
    unescape_first_line(text ? text : "", flat, sizeof flat);
    /* The refusal text is one long line; quoting its head is enough
     * for the harness to recognize it, plus the success marker. */
    char reply[1400];
    snprintf(reply, sizeof reply,
             "TEST DATA (scripted driver double, not a Muse): shell_exec is_error=%s result: %s",
             is_error ? "true" : "false", flat);
    emit_reply(reply);
    emit_final(0);
    free(text);
    free(res);
    return 0;
}

static int mode_images_btp(void) {
    char *turn = read_line(stdin);
    if (!turn) return 1;
    char *name = field_span(turn, "name");
    /* data length: span of the "data" field */
    char *data = field_span(turn, "data");
    char reply[512];
    snprintf(reply, sizeof reply,
             "TEST DATA (scripted driver double, not a Muse): btp image block name=%s base64_len=%zu",
             name ? name : "(none)", data ? strlen(data) : 0);
    emit_reply(reply);
    emit_final(0);
    free(name);
    free(data);
    free(turn);
    return 0;
}

static int mode_session(void) {
    int count = 0;
    char *turn;
    while ((turn = read_line(stdin)) != NULL) {
        count++;
        char *text = field_span(turn, "text");
        char first[256];
        unescape_first_line(text ? text : "", first, sizeof first);
        char reply[512];
        snprintf(reply, sizeof reply,
                 "TEST DATA (scripted driver double, not a Muse): session reply count=%d pid=%ld firstline: %s",
                 count, (long)getpid(), first);
        emit_reply(reply);
        emit_final(0);
        free(text);
        free(turn);
    }
    return 0;
}

static char *read_all_stdin(void) {
    size_t cap = 65536, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    size_t n;
    while ((n = fread(buf + len, 1, cap - len - 1, stdin)) > 0) {
        len += n;
        if (cap - len < 4096) {
            cap *= 2;
            buf = (char *)realloc(buf, cap);
            if (!buf) return NULL;
        }
    }
    buf[len] = '\0';
    return buf;
}

static int mode_plain(void) {
    char *all = read_all_stdin();
    if (!all) return 1;
    char first[256];
    size_t i = 0;
    while (all[i] && all[i] != '\n' && i + 1 < sizeof first) { first[i] = all[i]; i++; }
    first[i] = '\0';
    printf("TEST DATA (scripted driver double, not a Muse): plain reply. stdin first line: %s\n", first);
    const char *listing = strstr(all, "[attached images]");
    if (listing) {
        fputs("attached images listing seen:\n", stdout);
        /* Print the listing section (up to 8 lines). */
        const char *p = listing;
        int lines = 0;
        while (*p && lines < 9) {
            putchar(*p);
            if (*p == '\n') lines++;
            p++;
        }
        if (!p[-1] || p[-1] != '\n') putchar('\n');
    }
    fflush(stdout);
    free(all);
    return 0;
}

static int mode_slow(void) {
    char *all = read_all_stdin();
    free(all);
    const char *pf = getenv("DOUBLE_PIDFILE");
    if (pf && *pf) {
        FILE *f = fopen(pf, "w");
        if (f) { fprintf(f, "%ld", (long)getpid()); fclose(f); }
    }
    fputs("TEST DATA partial slow reply", stdout);
    fflush(stdout);
    sleep(30);
    fputs(" (finished)\n", stdout);
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv) {
    const char *mode = "plain";
    for (int i = 1; i + 1 < argc; i++)
        if (strcmp(argv[i], "--mode") == 0) mode = argv[i + 1];
    if (strcmp(mode, "tool") == 0) return mode_tool();
    if (strcmp(mode, "shell") == 0) return mode_shell();
    if (strcmp(mode, "images-btp") == 0) return mode_images_btp();
    if (strcmp(mode, "session") == 0) return mode_session();
    if (strcmp(mode, "slow") == 0) return mode_slow();
    return mode_plain();
}
