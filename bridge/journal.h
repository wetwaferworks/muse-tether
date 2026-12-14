/* journal.h - the bridge journal and the per-session conversation
 * journals (docs/CHAT-SPAN.md section 5.5). Append-and-flush per
 * event. Nothing secret is ever written here: callers pass event
 * text that names frame types, tools, and outcomes, never tokens
 * and never seed contents. */
#ifndef TETHER_BRIDGE_JOURNAL_H
#define TETHER_BRIDGE_JOURNAL_H

#include "config.h"

void journal_set_config(const BridgeConfig *cfg);

/* One line in bridge.journal: "<UTC ts> <event...>". Summaries are
 * collapsed to one line by the caller where needed. */
void bridge_journalf(const char *fmt, ...);

/* Append one turn to chat-sessions/<session_id>.jsonl in the app
 * store's format: {"ts","role","label","text","image"}. label may
 * be NULL. Returns 1 on success. */
int conv_journal_append(const BridgeConfig *cfg, const char *session_id,
                        const char *role, const char *label, const char *text);

/* 1 when a conversation journal already exists for session_id. */
int conv_journal_exists(const BridgeConfig *cfg, const char *session_id);

/* Render the journal as a plain transcript ("user: ..." /
 * "assistant: ..." / "tool: ..."), keeping only the last 128 KiB;
 * *truncated is set when older turns were dropped. Malloc'd. */
char *conv_journal_transcript(const BridgeConfig *cfg, const char *session_id, int *truncated);

/* Path of the conversation journal into out. */
void conv_journal_path(const BridgeConfig *cfg, const char *session_id, char *out, size_t out_len);

/* List session ids that have journals: fills ids (each 128 bytes,
 * up to max) and returns the count. */
int conv_journal_list_sessions(const BridgeConfig *cfg, char (*ids)[128], int max);

/* UTC now as YYYY-MM-DDTHH:MM:SSZ into out (>= 21 bytes). */
void bridge_now_utc(char *out, size_t out_len);

/* Collapse src to one line of at most max_len chars into dst. */
void bridge_oneline(char *dst, size_t dst_len, const char *src, size_t max_len);

#endif
