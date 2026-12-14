/* json.h - minimal JSON for Muse Tether.
 *
 * Written in-house: the project uses no external libraries beyond the C
 * standard library and OS APIs. This is a small DOM parser plus a string
 * builder with JSON escaping, sized for JSON-RPC messages, not a general
 * purpose JSON library.
 */
#ifndef MUSE_TETHER_JSON_H
#define MUSE_TETHER_JSON_H

#include <stddef.h>

typedef enum {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} JsonType;

typedef struct Json Json;
struct Json {
    JsonType type;
    double number;          /* JSON_NUMBER */
    int boolean;            /* JSON_BOOL */
    char *string;           /* JSON_STRING (owned, UTF-8, NUL-terminated) */
    Json **items;           /* JSON_ARRAY / JSON_OBJECT values */
    char **keys;            /* JSON_OBJECT keys (parallel to items) */
    size_t count;           /* JSON_ARRAY / JSON_OBJECT member count */
    size_t cap;
};

/* Parse a NUL-terminated JSON document. Returns NULL on error and, when
 * errbuf is given, writes a short human-readable reason there.
 * Nesting deeper than JSON_MAX_DEPTH (json.c) is an error, never a
 * crash: the parser is recursive, and it faces untrusted input on
 * the tailnet listener before authentication (code review
 * 2026-12-13, Finding 2). */
Json *json_parse(const char *text, char *errbuf, size_t errbuf_len);
void json_free(Json *value);

/* Object lookup: returns the member value or NULL. */
const Json *json_get(const Json *object, const char *key);
/* Typed accessors with defaults. */
const char *json_get_string(const Json *object, const char *key, const char *fallback);
double json_get_number(const Json *object, const char *key, double fallback);

/* Growable string buffer used to build output. */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
void sb_putn(StrBuf *sb, const char *text, size_t n);
void sb_puts(StrBuf *sb, const char *text);
void sb_putc(StrBuf *sb, char c);
void sb_printf(StrBuf *sb, const char *fmt, ...);
/* Append text as a quoted, escaped JSON string (including the quotes). */
void sb_put_json_string(StrBuf *sb, const char *text);

#endif /* MUSE_TETHER_JSON_H */
