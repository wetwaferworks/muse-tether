/* config.c - see config.h. Platform-neutral stdio; the only platform
 * touch is resolving the data directory through the server core,
 * which the app already links. */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/core.h"

#define CONFIG_LINE_MAX 2048
#define CONFIG_FILE_MAX (256 * 1024)

static void config_path(char *out, size_t out_len) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    snprintf(out, out_len, "%s/tether-app.conf", dir);
}

/* Load the whole file into a heap buffer (NULL when missing). */
static char *load_file(size_t *out_len) {
    char path[TETHER_PATH_MAX];
    config_path(path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(CONFIG_FILE_MAX + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, CONFIG_FILE_MAX, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

/* Length of the value for key in buf, and a pointer to it, or -1. */
static long find_value(const char *buf, const char *key,
                       const char **val_out) {
    size_t klen = strlen(key);
    const char *p = buf;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        if (linelen > klen && p[klen] == '=' &&
            strncmp(p, key, klen) == 0) {
            const char *v = p + klen + 1;
            size_t vlen = linelen - klen - 1;
            while (vlen > 0 && (v[vlen - 1] == '\r' || v[vlen - 1] == ' '))
                vlen--;
            if (val_out) *val_out = v;
            return (long)vlen;
        }
        p = eol ? eol + 1 : NULL;
    }
    return -1;
}

int mt_config_get(const char *key, char *out, size_t out_len) {
    if (!key || !out || out_len == 0) return 0;
    out[0] = '\0';
    char *buf = load_file(NULL);
    if (!buf) return 0;
    const char *val = NULL;
    long vlen = find_value(buf, key, &val);
    int ok = 0;
    if (vlen > 0) {
        size_t copy = (size_t)vlen;
        if (copy >= out_len) copy = out_len - 1;
        memcpy(out, val, copy);
        out[copy] = '\0';
        ok = 1;
    }
    free(buf);
    return ok;
}

long mt_config_get_long(const char *key, long def) {
    char buf[64];
    if (!mt_config_get(key, buf, sizeof buf)) return def;
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf) return def;
    return v;
}

int mt_config_set(const char *key, const char *value) {
    if (!key || !*key) return 0;
    if (!value) value = "";
    char path[TETHER_PATH_MAX];
    config_path(path, sizeof path);
    char *buf = load_file(NULL);

    FILE *f = fopen(path, "wb");
    if (!f) {
        free(buf);
        return 0;
    }
    if (!buf) {
        fputs("# Muse Tether app configuration.\n"
              "# One key=value per line; '#' lines are comments.\n"
              "# repo_dir: the muse-tether git checkout the Check for\n"
              "# updates button fetches, rebuilds, and relaunches from.\n"
              "# agent_command / agent_args: the local agent process the\n"
              "# conversation layer runs (docs/BUILD-OUT.md section 4).\n"
              "# agent_transport / remote_target / remote_host /\n"
              "# remote_port / remote_chatd_command: the Phase 3 remote\n"
              "# transport (docs/CHAT-SPAN.md section 4.2). The chat\n"
              "# pairing token is not a key in this file; it lives in\n"
              "# chat-token.txt in the data directory.\n",
              f);
    }

    int written = 0;
    if (buf) {
        /* Copy every line, replacing (or dropping, for an empty
         * value) the first line that sets this key. */
        size_t klen = strlen(key);
        const char *p = buf;
        while (*p) {
            const char *eol = strchr(p, '\n');
            size_t linelen = eol ? (size_t)(eol - p) + 1 : strlen(p);
            size_t content = linelen;
            if (content > 0 && p[content - 1] == '\n') content--;
            if (content > 0 && p[content - 1] == '\r') content--;
            int is_key = content > klen && p[klen] == '=' &&
                         strncmp(p, key, klen) == 0;
            if (is_key && !written) {
                if (*value) fprintf(f, "%s=%s\n", key, value);
                written = 1;
            } else if (is_key && written) {
                /* drop later duplicates of the same key */
            } else {
                fwrite(p, 1, linelen, f);
            }
            p += linelen;
        }
    }
    if (!written && *value) fprintf(f, "%s=%s\n", key, value);
    fclose(f);
    free(buf);
    return 1;
}
