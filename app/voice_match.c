/* voice_match.c - see voice_match.h. Pure C, no platform headers:
 * this file is compiled into the app and into the native unit test
 * (tests/test_voice.c) unchanged. */

#include "voice_match.h"

#include <string.h>

#define MATCH_BUF_MAX 512

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int is_trailing_punct(char c) {
    return c == '.' || c == ',' || c == '!' || c == '?' ||
           c == ';' || c == ':';
}

static char lower_of(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

/* Copy src into dst lowercased, with whitespace runs collapsed to a
 * single space, no leading or trailing space, and trailing
 * punctuation stripped. Always NUL-terminates when cap > 0. */
static void normalize(const char *src, char *dst, size_t cap) {
    size_t n = 0;
    int pending_space = 0;
    if (cap == 0) return;
    if (!src) src = "";
    for (const char *p = src; *p; p++) {
        char c = lower_of(*p);
        if (is_space(c)) {
            if (n > 0) pending_space = 1;
            continue;
        }
        if (pending_space) {
            if (n + 1 < cap) dst[n++] = ' ';
            pending_space = 0;
        }
        if (n + 1 < cap) dst[n++] = c;
    }
    dst[n] = '\0';
    /* Strip trailing punctuation, then any space that exposes. */
    while (n > 0 && is_trailing_punct(dst[n - 1])) dst[--n] = '\0';
    while (n > 0 && dst[n - 1] == ' ') dst[--n] = '\0';
}

static void set_out(char *out, size_t out_len, const char *value) {
    if (!out || out_len == 0) return;
    size_t i = 0;
    for (; value[i] && i + 1 < out_len; i++) out[i] = value[i];
    out[i] = '\0';
}

/* The tools the window can run, by the name the user speaks
 * (spaces) and the canonical name the tether client uses
 * (underscores). */
static const struct { const char *spoken; const char *canonical; }
kTools[] = {
    { "shell exec", "shell_exec" },
    { "repo status", "repo_status" },
    { "machine status", "machine_status" },
    { "read journal", "read_journal" },
    { NULL, NULL }
};

int voice_match_command_wake(const char *phrase, const char *wake,
                             char *action, size_t action_len,
                             char *arg, size_t arg_len) {
    char norm[MATCH_BUF_MAX];
    char wake_norm[128];
    set_out(action, action_len, "");
    set_out(arg, arg_len, "");
    if (!phrase) return 0;
    normalize(phrase, norm, sizeof norm);
    normalize((wake && *wake) ? wake : "tether",
              wake_norm, sizeof wake_norm);
    if (!wake_norm[0]) return 0;

    /* The phrase must begin with the wake word, followed by a
     * space (or one comma/colon and then the command). A phrase
     * that is only the wake word carries no command. */
    size_t wlen = strlen(wake_norm);
    if (strncmp(norm, wake_norm, wlen) != 0) return 0;
    const char *rest = norm + wlen;
    if (*rest == ',' || *rest == ':') rest++;
    if (*rest == ' ') rest++;
    else if (*rest != '\0') return 0; /* wake is only a prefix */
    if (!*rest) return 0;

    if (strcmp(rest, "connect") == 0) {
        set_out(action, action_len, "connect");
        return 1;
    }
    if (strcmp(rest, "disconnect") == 0) {
        set_out(action, action_len, "disconnect");
        return 1;
    }
    if (strcmp(rest, "send") == 0) {
        set_out(action, action_len, "send");
        return 1;
    }
    if (strcmp(rest, "stop") == 0) {
        set_out(action, action_len, "stop");
        return 1;
    }
    if (strcmp(rest, "check for updates") == 0) {
        set_out(action, action_len, "check_for_updates");
        return 1;
    }
    if (strncmp(rest, "run ", 4) == 0) {
        const char *tool = rest + 4;
        for (int i = 0; kTools[i].spoken; i++) {
            if (strcmp(tool, kTools[i].spoken) == 0) {
                set_out(action, action_len, "run");
                set_out(arg, arg_len, kTools[i].canonical);
                return 1;
            }
        }
        return 0; /* "tether run <unknown>" is dictation, not a guess */
    }
    return 0;
}

int voice_match_command(const char *phrase,
                        char *action, size_t action_len,
                        char *arg, size_t arg_len) {
    return voice_match_command_wake(phrase, NULL,
                                    action, action_len, arg, arg_len);
}
