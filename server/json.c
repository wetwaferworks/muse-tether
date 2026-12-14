/* json.c - see json.h. */
#include "json.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- string buffer ---------- */

void sb_init(StrBuf *sb) {
    sb->cap = 256;
    sb->len = 0;
    sb->buf = (char *)malloc(sb->cap);
    if (sb->buf) sb->buf[0] = '\0';
}

void sb_free(StrBuf *sb) {
    free(sb->buf);
    sb->buf = NULL;
    sb->len = sb->cap = 0;
}

static void sb_reserve(StrBuf *sb, size_t extra) {
    if (!sb->buf) sb_init(sb);
    if (sb->len + extra + 1 > sb->cap) {
        size_t want = sb->cap ? sb->cap : 256;
        while (want < sb->len + extra + 1) want *= 2;
        char *next = (char *)realloc(sb->buf, want);
        if (!next) return; /* out of memory: keep what we have */
        sb->buf = next;
        sb->cap = want;
    }
}

void sb_putn(StrBuf *sb, const char *text, size_t n) {
    if (!text || n == 0) return;
    sb_reserve(sb, n);
    if (sb->len + n + 1 > sb->cap) return;
    memcpy(sb->buf + sb->len, text, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

void sb_puts(StrBuf *sb, const char *text) {
    if (text) sb_putn(sb, text, strlen(text));
}

void sb_putc(StrBuf *sb, char c) {
    sb_putn(sb, &c, 1);
}

void sb_printf(StrBuf *sb, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) {
        sb_putn(sb, tmp, (size_t)n);
        return;
    }
    char *big = (char *)malloc((size_t)n + 1);
    if (!big) return;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb_putn(sb, big, (size_t)n);
    free(big);
}

void sb_put_json_string(StrBuf *sb, const char *text) {
    sb_putc(sb, '"');
    if (text) {
        for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
            switch (*p) {
                case '"':  sb_puts(sb, "\\\""); break;
                case '\\': sb_puts(sb, "\\\\"); break;
                case '\b': sb_puts(sb, "\\b"); break;
                case '\f': sb_puts(sb, "\\f"); break;
                case '\n': sb_puts(sb, "\\n"); break;
                case '\r': sb_puts(sb, "\\r"); break;
                case '\t': sb_puts(sb, "\\t"); break;
                default:
                    if (*p < 0x20) sb_printf(sb, "\\u%04x", *p);
                    else sb_putc(sb, (char)*p);
            }
        }
    }
    sb_putc(sb, '"');
}

/* ---------- DOM ---------- */

static Json *json_new(JsonType type) {
    Json *v = (Json *)calloc(1, sizeof(Json));
    if (v) v->type = type;
    return v;
}

void json_free(Json *v) {
    if (!v) return;
    free(v->string);
    for (size_t i = 0; i < v->count; i++) {
        free(v->keys ? v->keys[i] : NULL);
        json_free(v->items ? v->items[i] : NULL);
    }
    free(v->keys);
    free(v->items);
    free(v);
}

static int json_push(Json *parent, char *key, Json *child) {
    if (parent->count == parent->cap) {
        size_t want = parent->cap ? parent->cap * 2 : 8;
        Json **items = (Json **)realloc(parent->items, want * sizeof(Json *));
        if (!items) return 0;
        parent->items = items;
        if (parent->type == JSON_OBJECT) {
            char **keys = (char **)realloc(parent->keys, want * sizeof(char *));
            if (!keys) return 0;
            parent->keys = keys;
        }
        parent->cap = want;
    }
    if (parent->type == JSON_OBJECT) parent->keys[parent->count] = key;
    parent->items[parent->count] = child;
    parent->count++;
    return 1;
}

const Json *json_get(const Json *object, const char *key) {
    if (!object || object->type != JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < object->count; i++)
        if (strcmp(object->keys[i], key) == 0) return object->items[i];
    return NULL;
}

const char *json_get_string(const Json *object, const char *key, const char *fallback) {
    const Json *v = json_get(object, key);
    if (v && v->type == JSON_STRING) return v->string;
    return fallback;
}

double json_get_number(const Json *object, const char *key, double fallback) {
    const Json *v = json_get(object, key);
    if (v && v->type == JSON_NUMBER) return v->number;
    return fallback;
}

/* ---------- parser ---------- */

typedef struct {
    const char *p;
    char *errbuf;
    size_t errbuf_len;
} Parser;

static void parse_fail(Parser *ps, const char *why) {
    if (ps->errbuf && ps->errbuf_len)
        snprintf(ps->errbuf, ps->errbuf_len, "%s near '%.20s'", why, ps->p);
}

static void skip_ws(Parser *ps) {
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r') ps->p++;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void sb_put_utf8(StrBuf *sb, unsigned cp) {
    char out[4];
    if (cp < 0x80) {
        out[0] = (char)cp;
        sb_putn(sb, out, 1);
    } else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        sb_putn(sb, out, 2);
    } else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        sb_putn(sb, out, 3);
    } else {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        sb_putn(sb, out, 4);
    }
}

/* Parses a string literal; ps->p must be at the opening quote. */
static char *parse_string_raw(Parser *ps) {
    StrBuf sb;
    sb_init(&sb);
    ps->p++; /* opening quote */
    while (*ps->p && *ps->p != '"') {
        unsigned char c = (unsigned char)*ps->p;
        if (c == '\\') {
            ps->p++;
            char e = *ps->p;
            if (!e) break;
            ps->p++;
            switch (e) {
                case '"':  sb_putc(&sb, '"'); break;
                case '\\': sb_putc(&sb, '\\'); break;
                case '/':  sb_putc(&sb, '/'); break;
                case 'b':  sb_putc(&sb, '\b'); break;
                case 'f':  sb_putc(&sb, '\f'); break;
                case 'n':  sb_putc(&sb, '\n'); break;
                case 'r':  sb_putc(&sb, '\r'); break;
                case 't':  sb_putc(&sb, '\t'); break;
                case 'u': {
                    unsigned cp = 0;
                    int ok = 1;
                    for (int i = 0; i < 4; i++) {
                        int h = hexval(ps->p[i]);
                        if (h < 0) { ok = 0; break; }
                        cp = (cp << 4) | (unsigned)h;
                    }
                    if (!ok) { parse_fail(ps, "bad \\u escape"); sb_free(&sb); return NULL; }
                    ps->p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && ps->p[0] == '\\' && ps->p[1] == 'u') {
                        unsigned lo = 0;
                        int ok2 = 1;
                        for (int i = 0; i < 4; i++) {
                            int h = hexval(ps->p[2 + i]);
                            if (h < 0) { ok2 = 0; break; }
                            lo = (lo << 4) | (unsigned)h;
                        }
                        if (ok2 && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            ps->p += 6;
                        }
                    }
                    sb_put_utf8(&sb, cp);
                    break;
                }
                default:
                    parse_fail(ps, "bad escape");
                    sb_free(&sb);
                    return NULL;
            }
        } else if (c < 0x20) {
            parse_fail(ps, "control character in string");
            sb_free(&sb);
            return NULL;
        } else {
            sb_putc(&sb, (char)c);
            ps->p++;
        }
    }
    if (*ps->p != '"') {
        parse_fail(ps, "unterminated string");
        sb_free(&sb);
        return NULL;
    }
    ps->p++; /* closing quote */
    return sb.buf; /* caller owns */
}

/* Maximum nesting depth the parser accepts. JSON-RPC messages
 * nest a handful of levels; the cap exists because this parser is
 * recursive and reads untrusted lines (on the listener, before
 * authentication). Past the cap the parse fails with an error:
 * it must never take the process down (code review 2026-12-13,
 * Finding 2: a 200,000-deep nested array segfaulted the server
 * on both transports). The cap also bounds json_free's
 * recursion, since trees only come from this parser. */
#define JSON_MAX_DEPTH 64

static Json *parse_value(Parser *ps, int depth);

static Json *parse_object(Parser *ps, int depth) {
    Json *obj = json_new(JSON_OBJECT);
    if (!obj) return NULL;
    ps->p++; /* { */
    skip_ws(ps);
    if (*ps->p == '}') { ps->p++; return obj; }
    for (;;) {
        skip_ws(ps);
        if (*ps->p != '"') { parse_fail(ps, "expected object key"); json_free(obj); return NULL; }
        char *key = parse_string_raw(ps);
        if (!key) { json_free(obj); return NULL; }
        skip_ws(ps);
        if (*ps->p != ':') { parse_fail(ps, "expected ':'"); free(key); json_free(obj); return NULL; }
        ps->p++;
        Json *child = parse_value(ps, depth + 1);
        if (!child) { free(key); json_free(obj); return NULL; }
        if (!json_push(obj, key, child)) { free(key); json_free(child); json_free(obj); return NULL; }
        skip_ws(ps);
        if (*ps->p == ',') { ps->p++; continue; }
        if (*ps->p == '}') { ps->p++; return obj; }
        parse_fail(ps, "expected ',' or '}'");
        json_free(obj);
        return NULL;
    }
}

static Json *parse_array(Parser *ps, int depth) {
    Json *arr = json_new(JSON_ARRAY);
    if (!arr) return NULL;
    ps->p++; /* [ */
    skip_ws(ps);
    if (*ps->p == ']') { ps->p++; return arr; }
    for (;;) {
        Json *child = parse_value(ps, depth + 1);
        if (!child) { json_free(arr); return NULL; }
        if (!json_push(arr, NULL, child)) { json_free(child); json_free(arr); return NULL; }
        skip_ws(ps);
        if (*ps->p == ',') { ps->p++; continue; }
        if (*ps->p == ']') { ps->p++; return arr; }
        parse_fail(ps, "expected ',' or ']'");
        json_free(arr);
        return NULL;
    }
}

static Json *parse_value(Parser *ps, int depth) {
    skip_ws(ps);
    char c = *ps->p;
    if (c == '{' || c == '[') {
        if (depth >= JSON_MAX_DEPTH) {
            parse_fail(ps, "JSON nested too deeply");
            return NULL;
        }
        return c == '{' ? parse_object(ps, depth) : parse_array(ps, depth);
    }
    if (c == '"') {
        Json *v = json_new(JSON_STRING);
        if (!v) return NULL;
        v->string = parse_string_raw(ps);
        if (!v->string) { json_free(v); return NULL; }
        return v;
    }
    if (c == 't' && strncmp(ps->p, "true", 4) == 0) {
        Json *v = json_new(JSON_BOOL);
        if (v) { v->boolean = 1; ps->p += 4; }
        return v;
    }
    if (c == 'f' && strncmp(ps->p, "false", 5) == 0) {
        Json *v = json_new(JSON_BOOL);
        if (v) { v->boolean = 0; ps->p += 5; }
        return v;
    }
    if (c == 'n' && strncmp(ps->p, "null", 4) == 0) {
        ps->p += 4;
        return json_new(JSON_NULL);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        char *end = NULL;
        double d = strtod(ps->p, &end);
        if (end == ps->p) { parse_fail(ps, "bad number"); return NULL; }
        Json *v = json_new(JSON_NUMBER);
        if (v) { v->number = d; ps->p = end; }
        return v;
    }
    parse_fail(ps, "unexpected character");
    return NULL;
}

Json *json_parse(const char *text, char *errbuf, size_t errbuf_len) {
    if (errbuf && errbuf_len) errbuf[0] = '\0';
    if (!text) return NULL;
    Parser ps = { text, errbuf, errbuf_len };
    Json *v = parse_value(&ps, 0);
    if (!v) return NULL;
    skip_ws(&ps);
    if (*ps.p != '\0') {
        parse_fail(&ps, "trailing characters");
        json_free(v);
        return NULL;
    }
    return v;
}
