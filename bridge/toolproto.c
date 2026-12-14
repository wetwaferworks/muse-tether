#define _POSIX_C_SOURCE 200809L
/* toolproto.c - see toolproto.h. */
#include "toolproto.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "journal.h"

char *tp_strdup(const char *s) { return strdup(s ? s : ""); }

long tp_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

void lr_init(LineReader *lr, int fd) {
    lr->fd = fd;
    lr->start = lr->end = 0;
    lr->eof = 0;
}

int lr_ready(LineReader *lr) {
    if (lr->start < lr->end) return 1;
    if (lr->fd < 0) return 0;
    struct pollfd p = { .fd = lr->fd, .events = POLLIN };
    return poll(&p, 1, 0) > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR));
}

char *lr_read_line(LineReader *lr, int timeout_ms, int *why) {
    if (why) *why = 0;
    StrBuf out;
    sb_init(&out);
    long deadline = tp_now_ms() + (timeout_ms < 0 ? 0 : timeout_ms);
    int got_any = 0;
    for (;;) {
        /* Look for a newline in the buffer. */
        for (size_t i = lr->start; i < lr->end; i++) {
            if (lr->buf[i] == '\n') {
                size_t n = i - lr->start;
                sb_putn(&out, lr->buf + lr->start, n);
                lr->start = i + 1;
                if (lr->start == lr->end) lr->start = lr->end = 0;
                if (out.len && out.buf && out.buf[out.len - 1] == '\r') {
                    out.buf[--out.len] = '\0';
                }
                return out.buf ? out.buf : tp_strdup("");
            }
        }
        if (lr->start < lr->end) {
            /* Partial line: move it out and keep filling. */
            sb_putn(&out, lr->buf + lr->start, lr->end - lr->start);
            got_any = 1;
            lr->start = lr->end = 0;
        }
        if (lr->eof) {
            if (why) *why = 0;
            if (got_any || out.len) return out.buf ? out.buf : tp_strdup("");
            sb_free(&out);
            return NULL;
        }
        long remain = deadline - tp_now_ms();
        if (remain < 0) remain = 0;
        struct pollfd p = { .fd = lr->fd, .events = POLLIN };
        int r = poll(&p, 1, (int)remain);
        if (r == 0) {
            if (why) *why = 1;
            if (got_any || out.len) return out.buf ? out.buf : tp_strdup("");
            sb_free(&out);
            return NULL;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            if (why) *why = 2;
            sb_free(&out);
            return NULL;
        }
        if (p.revents & (POLLIN | POLLHUP | POLLERR)) {
            if (lr->end == sizeof lr->buf) { /* buffer full without newline: flush as a piece */
                continue;
            }
            ssize_t n = read(lr->fd, lr->buf + lr->end, sizeof lr->buf - lr->end);
            if (n == 0) { lr->eof = 1; continue; }
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                lr->eof = 1;
                continue;
            }
            lr->end += (size_t)n;
        }
    }
}

static void ser_into(StrBuf *sb, const Json *v) {
    if (!v) { sb_puts(sb, "null"); return; }
    switch (v->type) {
    case JSON_NULL: sb_puts(sb, "null"); break;
    case JSON_BOOL: sb_puts(sb, v->boolean ? "true" : "false"); break;
    case JSON_NUMBER: {
        double d = v->number;
        if (d == (double)(long long)d) sb_printf(sb, "%lld", (long long)d);
        else sb_printf(sb, "%.17g", d);
        break;
    }
    case JSON_STRING: sb_put_json_string(sb, v->string ? v->string : ""); break;
    case JSON_ARRAY:
        sb_putc(sb, '[');
        for (size_t i = 0; i < v->count; i++) { if (i) sb_putc(sb, ','); ser_into(sb, v->items[i]); }
        sb_putc(sb, ']');
        break;
    case JSON_OBJECT:
        sb_putc(sb, '{');
        for (size_t i = 0; i < v->count; i++) {
            if (i) sb_putc(sb, ',');
            sb_put_json_string(sb, v->keys[i]);
            sb_putc(sb, ':');
            ser_into(sb, v->items[i]);
        }
        sb_putc(sb, '}');
        break;
    }
}

char *tp_json_serialize(const Json *v) {
    StrBuf sb;
    sb_init(&sb);
    ser_into(&sb, v);
    return sb.buf ? sb.buf : tp_strdup("null");
}

static int b64_val(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

unsigned char *tp_b64_decode(const char *text, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!text) return NULL;
    size_t n = strlen(text);
    unsigned char *out = (unsigned char *)malloc(n * 3 / 4 + 4);
    if (!out) return NULL;
    size_t w = 0;
    int acc = 0, bits = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '=' ) break;
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
        int v = b64_val(c);
        if (v < 0) { free(out); return NULL; }
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[w++] = (unsigned char)((acc >> bits) & 0xFF);
        }
    }
    out[w] = '\0';
    if (out_len) *out_len = w;
    return out;
}

char *tp_b64_encode(const unsigned char *data, size_t len) {
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    StrBuf sb;
    sb_init(&sb);
    for (size_t i = 0; i < len; i += 3) {
        unsigned a = data[i];
        unsigned b = i + 1 < len ? data[i + 1] : 0;
        unsigned c = i + 2 < len ? data[i + 2] : 0;
        sb_putc(&sb, tab[a >> 2]);
        sb_putc(&sb, tab[((a & 3) << 4) | (b >> 4)]);
        sb_putc(&sb, i + 1 < len ? tab[((b & 15) << 2) | (c >> 6)] : '=');
        sb_putc(&sb, i + 2 < len ? tab[c & 63] : '=');
    }
    return sb.buf ? sb.buf : tp_strdup("");
}

char *tp_build_seed_block(const BridgeConfig *cfg, const char *session_id, int tools_up) {
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb,
              "Muse Tether bench endpoint '%s': you are the agent process seated at the "
              "bench end of a Muse Tether remote chat session (session %s). Your replies "
              "go to the Tether app on the workstation. You are not the main Muse chat; "
              "your memory is the seed files below, this session's transcript, and what "
              "you keep while you run.\n",
              cfg->endpoint_id, session_id ? session_id : "");
    if (strcmp(cfg->driver_class, "plain") == 0)
        sb_puts(&sb, "This session has no Tether tools (driver class plain).\n");
    else if (tools_up)
        sb_puts(&sb, "The Tether tools are available to you through the bridge in this session.\n");
    else
        sb_puts(&sb, "The Tether tool connection is currently down; this session is running without tools until it reconnects.\n");
    for (int i = 0; i < cfg->seed_count; i++) {
        const char *path = cfg->seed_files[i];
        FILE *f = fopen(path, "rb");
        if (!f) {
            sb_printf(&sb, "[seed file: %s (could not be read)]\n", path);
            bridge_journalf("seed session=%s file=%s size=unreadable", session_id, path);
            continue;
        }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        sb_printf(&sb, "[seed file: %s]\n", path);
        bridge_journalf("seed session=%s file=%s size=%ld", session_id, path, sz);
        char chunk[8192];
        size_t n;
        while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) sb_putn(&sb, chunk, n);
        fclose(f);
        sb_putc(&sb, '\n');
    }
    return sb.buf ? sb.buf : tp_strdup("");
}

void tp_tool_summary(char *dst, size_t dst_len, const char *tool, const Json *args) {
    const char *subject = NULL;
    if (args) {
        subject = json_get_string(args, "command", NULL);
        if (!subject) subject = json_get_string(args, "path", NULL);
        if (!subject) subject = json_get_string(args, "name", NULL);
    }
    char one[256];
    bridge_oneline(one, sizeof one, subject ? subject : "", 160);
    if (one[0]) snprintf(dst, dst_len, "%s %s", tool ? tool : "?", one);
    else snprintf(dst, dst_len, "%s", tool ? tool : "?");
}

int tp_tool_known(char (*names)[64], int count, const char *name) {
    if (!name) return 0;
    for (int i = 0; i < count; i++) if (strcmp(names[i], name) == 0) return 1;
    return 0;
}
