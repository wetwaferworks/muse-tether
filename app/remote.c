/* remote.c - see remote.h.
 *
 * First half: the transport-free chat/1 protocol core (pure C,
 * libc + server/json.c only), bench-testable natively.
 * Second half, under _WIN32: chatd supervision following
 * tether.c's discipline - anonymous pipes, one worker thread
 * owns chatd's stdout and the frame parser, a generation counter
 * bumped on every start/stop, heap payloads posted to the notify
 * window with agent.h's ownership.
 */
#include "remote.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/json.h"

/* ---------- small helpers ---------- */

static char *dup_str(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void copy_str(char *dst, size_t dst_len, const char *src) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int buf_append(char **buf, size_t *len, size_t *cap,
                      const char *add, size_t add_len) {
    if (*len + add_len + 1 > *cap) {
        size_t ncap = (*len + add_len + 1) * 2;
        if (ncap < 64) ncap = 64;
        char *next = (char *)realloc(*buf, ncap);
        if (!next) return 0;
        *buf = next;
        *cap = ncap;
    }
    memcpy(*buf + *len, add, add_len);
    *len += add_len;
    (*buf)[*len] = '\0';
    return 1;
}

/* ---------- the status texts (section 4.4, in spirit) ---------- */

void remote_status_text(RemoteStatus status,
                        const RemoteStatusInfo *info,
                        char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    RemoteStatusInfo blank;
    if (!info) {
        memset(&blank, 0, sizeof blank);
        blank.tools_count = -1;
        info = &blank;
    }
    switch (status) {
    case REMOTE_STATUS_NOT_CONFIGURED:
        snprintf(out, out_len,
                 "Remote chat is selected, but no endpoint is "
                 "configured. Set the target and a chat pairing "
                 "token in Settings, or switch back to the local "
                 "agent.");
        break;
    case REMOTE_STATUS_RENDEZVOUS_DOWN:
        snprintf(out, out_len,
                 "The chat rendezvous (tether-chatd) could not "
                 "start: %s. Remote chat is unavailable; local "
                 "mode is unaffected.",
                 info->detail[0] ? info->detail
                                  : "it exited repeatedly");
        break;
    case REMOTE_STATUS_CONNECTING:
        snprintf(out, out_len,
                 "Connecting: waiting for the bench endpoint to "
                 "reach this machine's chat rendezvous.");
        break;
    case REMOTE_STATUS_UNREACHABLE:
        snprintf(out, out_len,
                 "Waiting for the bench endpoint. Nothing has "
                 "connected to this machine's chat rendezvous. If "
                 "the bench bridge is running, it retries on its "
                 "own; if this is the first connection to this "
                 "address, it may be waiting for a network "
                 "approval only JD can give.");
        break;
    case REMOTE_STATUS_AUTH_REFUSED:
        snprintf(out, out_len,
                 "The bench endpoint connected but was refused: "
                 "the chat pairing token on the bench does not "
                 "match this machine's. Update one side in "
                 "Settings (workstation) or bridge config "
                 "(bench).");
        break;
    case REMOTE_STATUS_TARGET_MISMATCH:
        snprintf(out, out_len,
                 "A different endpoint ('%s') is connected to the "
                 "rendezvous. It is not the selected target "
                 "'%s', so turns are not being sent to it.",
                 info->endpoint_id, info->target);
        break;
    case REMOTE_STATUS_DRIVER_EMPTY:
        snprintf(out, out_len,
                 "The bench endpoint is connected, but no agent "
                 "driver is configured on the bench. Chat has "
                 "nowhere to land yet: set driver_command in the "
                 "bridge config.");
        break;
    case REMOTE_STATUS_TOOLS_DOWN:
        snprintf(out, out_len,
                 "The bench endpoint is connected, but its "
                 "Tether tool connection to this machine is down "
                 "(%s). Chat continues without tools until it "
                 "reconnects.",
                 strcmp(info->tools_leg, "auth") == 0
                     ? "auth refused"
                     : "down");
        break;
    case REMOTE_STATUS_READY:
        if (info->driver_mode[0] && info->tools_count >= 0)
            snprintf(out, out_len,
                     "Remote session ready: endpoint '%s', driver "
                     "%s/%s, tools up (%d).",
                     info->endpoint_id, info->driver_mode,
                     info->driver_class[0] ? info->driver_class
                                            : "plain",
                     info->tools_count);
        else
            snprintf(out, out_len,
                     "Remote session ready: endpoint '%s', tools "
                     "up.", info->endpoint_id);
        break;
    }
}

/* ---------- the splitter (section 4.1) ---------- */

/* Length of the incomplete multi-byte UTF-8 sequence at the end
 * of buf[0..len), or 0 when the tail is complete (or invalid, in
 * which case the bytes pass through as they are). */
static size_t utf8_incomplete_tail(const unsigned char *buf,
                                   size_t len) {
    size_t i = len;
    size_t cont = 0;
    while (i > 0 && cont < 3) {
        unsigned char c = buf[i - 1];
        if ((c & 0xC0) == 0x80) { cont++; i--; continue; }
        if ((c & 0x80) == 0) return 0; /* ASCII tail: complete */
        /* A lead byte: how many continuations does it want? */
        size_t want = (c & 0xE0) == 0xC0 ? 1
                      : (c & 0xF0) == 0xE0 ? 2
                      : (c & 0xF8) == 0xF0 ? 3 : 0;
        return cont < want ? len - (i - 1) : 0;
    }
    return 0;
}

void remote_splitter_reset(RemoteSplitter *sp) {
    sp->len = 0;
    sp->hold_len = 0;
    if (sp->buf) sp->buf[0] = '\0';
}

void remote_splitter_destroy(RemoteSplitter *sp) {
    free(sp->buf);
    sp->buf = NULL;
    sp->len = sp->cap = 0;
    sp->hold_len = 0;
}

void remote_splitter_feed(RemoteSplitter *sp, const char *text,
                          size_t text_len, RemoteLineFn emit,
                          void *ctx) {
    if (!text) return;
    /* Prepend any held UTF-8 tail bytes to this chunk. */
    const unsigned char *data = (const unsigned char *)text;
    unsigned char *joined = NULL;
    size_t joined_len = 0;
    if (sp->hold_len > 0) {
        joined = (unsigned char *)malloc(sp->hold_len + text_len + 1);
        if (!joined) return;
        memcpy(joined, sp->hold, sp->hold_len);
        memcpy(joined + sp->hold_len, text, text_len);
        joined_len = sp->hold_len + text_len;
        data = joined;
        sp->hold_len = 0;
    } else {
        joined_len = text_len;
    }
    size_t hold = utf8_incomplete_tail(data, joined_len);
    size_t usable = joined_len - hold;
    if (hold > 0 && hold <= sizeof sp->hold) {
        memcpy(sp->hold, data + usable, hold);
        sp->hold_len = hold;
    } else if (hold > 0) {
        usable = joined_len; /* cannot happen for valid UTF-8 */
    }
    for (size_t i = 0; i < usable; i++) {
        char c = (char)data[i];
        if (c == '\n') {
            size_t linelen = sp->len;
            if (linelen && sp->buf[linelen - 1] == '\r') linelen--;
            if (!sp->buf) {
                /* An empty line still emits. */
                if (emit) emit(ctx, "");
            } else {
                sp->buf[linelen] = '\0';
                if (emit) emit(ctx, sp->buf);
            }
            sp->len = 0;
            if (sp->buf) sp->buf[0] = '\0';
        } else {
            char one = c;
            buf_append(&sp->buf, &sp->len, &sp->cap, &one, 1);
        }
    }
    free(joined);
}

void remote_splitter_flush(RemoteSplitter *sp, RemoteLineFn emit,
                           void *ctx) {
    if (sp->hold_len > 0) {
        /* The turn ended mid-sequence: the held bytes go out as
         * they are rather than vanishing. */
        buf_append(&sp->buf, &sp->len, &sp->cap,
                   (const char *)sp->hold, sp->hold_len);
        sp->hold_len = 0;
    }
    if (sp->len > 0 && sp->buf) {
        size_t linelen = sp->len;
        if (linelen && sp->buf[linelen - 1] == '\r') linelen--;
        sp->buf[linelen] = '\0';
        if (emit) emit(ctx, sp->buf);
    }
    remote_splitter_reset(sp);
}

/* ---------- images mapping (section 4.1) ---------- */

int remote_images_enum(const char *word) {
    if (!word) return AGENT_IMAGES_NONE;
    if (strcmp(word, "args") == 0) return AGENT_IMAGES_ARGS;
    if (strcmp(word, "stdin") == 0) return AGENT_IMAGES_STDIN;
    if (strcmp(word, "blocks") == 0) return AGENT_IMAGES_ARGS;
    return AGENT_IMAGES_NONE;
}

/* ---------- the core ---------- */

void remote_core_init(RemoteCore *core) {
    memset(core, 0, sizeof *core);
    core->generation = 1;
    core->info.tools_count = -1;
    copy_str(core->info.tools_leg, sizeof core->info.tools_leg, "");
    copy_str(core->info.last_images_word,
             sizeof core->info.last_images_word, "none");
}

void remote_core_destroy(RemoteCore *core) {
    remote_splitter_destroy(&core->splitter);
    free(core->accum);
    core->accum = NULL;
    core->accum_len = core->accum_cap = 0;
}

void remote_core_set_image_inbox(RemoteCore *core, const char *dir) {
    copy_str(core->image_inbox, sizeof core->image_inbox,
             dir ? dir : "");
}

/* ---------- tool-result image saving (section 3.6) ----------
 * Coordinator addition at integration: the App crew's core
 * announced a tool result's image and discarded the bytes
 * (its note, deviation 5). The core now decodes the base64
 * data and writes it to a temp file in the image inbox; the
 * sink's image callback hands the window a RemoteImage so it
 * can move the file beside the session. A failed save is
 * reported as an activity line, never silently dropped. */

static void sink_activity(const RemoteSink *sink, unsigned gen,
                          const char *text); /* defined below */

static int b64_val(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static unsigned char *b64_decode(const char *in, size_t *out_len) {
    size_t n = strlen(in);
    unsigned char *out =
        (unsigned char *)malloc((n / 4 + 1) * 3 + 1);
    if (!out) return NULL;
    size_t o = 0;
    unsigned acc = 0;
    int acc_bits = 0;
    for (size_t i = 0; i < n; i++) {
        if (in[i] == '=') break;
        int v = b64_val((unsigned char)in[i]);
        if (v < 0) continue; /* whitespace and stray characters */
        acc = (acc << 6) | (unsigned)v;
        acc_bits += 6;
        if (acc_bits >= 8) {
            acc_bits -= 8;
            out[o++] = (unsigned char)((acc >> acc_bits) & 0xff);
        }
    }
    *out_len = o;
    return out;
}

static void sanitize_image_name(char *name) {
    for (char *p = name; *p; p++) {
        char c = *p;
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '-' ||
                 c == '_';
        if (!ok) *p = '_';
    }
    if (name[0] == '\0' || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0)
        copy_str(name, 128, "image.bin");
}

static void core_save_tool_image(RemoteCore *core,
                                 const RemoteSink *sink, unsigned gen,
                                 const Json *image) {
    const char *name = json_get_string(image, "name", "image");
    const char *data = json_get_string(image, "data", NULL);
    if (!data || !*data || !core->image_inbox[0] || !sink ||
        !sink->image)
        return;
    size_t len = 0;
    unsigned char *bytes = b64_decode(data, &len);
    if (!bytes) return;
    char safe[128];
    copy_str(safe, sizeof safe, name);
    sanitize_image_name(safe);
    char path[1024];
    snprintf(path, sizeof path, "%s/mt-remote-%s-%s",
             core->image_inbox,
             core->turn_id[0] ? core->turn_id : "turn", safe);
    FILE *f = fopen(path, "wb");
    int saved = 0;
    if (f) {
        saved = fwrite(bytes, 1, len, f) == len;
        if (fclose(f) != 0) saved = 0;
    }
    free(bytes);
    if (!saved) {
        char buf[256];
        snprintf(buf, sizeof buf,
                 "tool result image could not be saved on this "
                 "machine: %s",
                 safe);
        sink_activity(sink, gen, buf);
        return;
    }
    RemoteImage *ri = (RemoteImage *)malloc(sizeof *ri);
    if (!ri) return;
    ri->name = dup_str(safe);
    ri->temp_path = dup_str(path);
    if (!ri->name || !ri->temp_path) {
        free(ri->name);
        free(ri->temp_path);
        free(ri);
        return;
    }
    sink->image(sink->ctx, ri, gen);
}

void remote_core_set_target(RemoteCore *core, const char *target) {
    copy_str(core->info.target, sizeof core->info.target, target);
}

void remote_core_note_transport_start(RemoteCore *core,
                                      uint64_t now_ms) {
    core->transport_started_ms = now_ms;
    core->waiting_since_ms = now_ms;
    core->chatd_up = 1;
}

unsigned remote_core_bump_generation(RemoteCore *core) {
    core->generation++;
    if (core->generation == 0) core->generation = 1;
    core->running = 0;
    core->stopped = 0;
    core->ack_driver_empty = 0;
    remote_splitter_reset(&core->splitter);
    core->accum_len = 0;
    if (core->accum) core->accum[0] = '\0';
    return core->generation;
}

RemoteStatus remote_core_status(const RemoteCore *core,
                                uint64_t now_ms) {
    const RemoteStatusInfo *in = &core->info;
    if (!core->configured) return REMOTE_STATUS_NOT_CONFIGURED;
    if (core->refuse_sends) return REMOTE_STATUS_RENDEZVOUS_DOWN;
    if (strcmp(in->bridge, "auth_refused") == 0)
        return REMOTE_STATUS_AUTH_REFUSED;
    if (strcmp(in->bridge, "connected") == 0) {
        if (in->target[0] && in->endpoint_id[0] &&
            strcmp(in->endpoint_id, in->target) != 0)
            return REMOTE_STATUS_TARGET_MISMATCH;
        if (!in->driver_configured) return REMOTE_STATUS_DRIVER_EMPTY;
        if (strcmp(in->tools_leg, "up") != 0)
            return REMOTE_STATUS_TOOLS_DOWN;
        return REMOTE_STATUS_READY;
    }
    /* waiting / gone / no bridge yet: the grace decides which
     * face of state 3 this is. */
    uint64_t since = core->waiting_since_ms;
    if (now_ms >= since && now_ms - since < REMOTE_CONNECT_GRACE_MS)
        return REMOTE_STATUS_CONNECTING;
    return REMOTE_STATUS_UNREACHABLE;
}

void remote_core_status_info(const RemoteCore *core, uint64_t now_ms,
                             RemoteStatusInfo *out) {
    if (!out) return;
    *out = core->info;
    out->status = remote_core_status(core, now_ms);
    out->chatd_deaths = core->info.chatd_deaths;
}

int remote_core_check_send(const RemoteCore *core, uint64_t now_ms) {
    if (!core->configured) return AGENT_NOT_CONFIGURED;
    if (core->running) return AGENT_BUSY;
    RemoteStatus st = remote_core_status(core, now_ms);
    switch (st) {
    case REMOTE_STATUS_AUTH_REFUSED:
        return REMOTE_AUTH_REFUSED;
    case REMOTE_STATUS_TARGET_MISMATCH:
        return REMOTE_UNREACHABLE;
    case REMOTE_STATUS_RENDEZVOUS_DOWN:
        return REMOTE_UNREACHABLE;
    case REMOTE_STATUS_NOT_CONFIGURED:
        return AGENT_NOT_CONFIGURED;
    case REMOTE_STATUS_UNREACHABLE:
    case REMOTE_STATUS_CONNECTING:
        /* The Win32 layer waits out the grace before consulting
         * this gate for a first send; the gate itself refuses
         * while no bridge is connected. */
        if (strcmp(core->info.bridge, "connected") != 0)
            return REMOTE_UNREACHABLE;
        return AGENT_OK;
    default:
        return AGENT_OK;
    }
}

/* Accumulate one streamed line (agent.c's accum discipline). */
static void accum_add_line(RemoteCore *core, const char *line) {
    size_t add = strlen(line);
    if (core->accum_len > 0)
        buf_append(&core->accum, &core->accum_len, &core->accum_cap,
                   "\n", 1);
    buf_append(&core->accum, &core->accum_len, &core->accum_cap,
               line, add);
}

/* Complete the in-flight turn exactly once through the sink. */
static void finish_with_done(RemoteCore *core, MtAgentDone *done,
                             const RemoteSink *sink, unsigned gen) {
    if (!core->running) {
        free(done->text);
        free(done);
        return;
    }
    core->running = 0;
    core->turn_images_delivered = done->images_delivered;
    remote_splitter_reset(&core->splitter);
    if (sink && sink->done) sink->done(sink->ctx, done, gen);
    else {
        free(done->text);
        free(done);
    }
}

static MtAgentDone *new_done(void) {
    return (MtAgentDone *)calloc(1, sizeof(MtAgentDone));
}

int remote_done_from_frame(const char *line, int ack_empty,
                           MtAgentDone **out,
                           char *images_word_out,
                           size_t images_word_len,
                           int *truncated_out) {
    if (out) *out = NULL;
    if (images_word_out && images_word_len)
        copy_str(images_word_out, images_word_len, "none");
    if (truncated_out) *truncated_out = 0;
    if (!line) return 0;
    char perr[128];
    Json *root = json_parse(line, perr, sizeof perr);
    if (!root) return 0;
    const char *type = json_get_string(root, "type", NULL);
    if (!type || strcmp(type, "chat/done") != 0) {
        json_free(root);
        return 0;
    }
    MtAgentDone *done = new_done();
    if (!done) {
        json_free(root);
        return 0;
    }
    const char *state = json_get_string(root, "state", "error");
    const char *text = json_get_string(root, "text", "");
    const char *error = json_get_string(root, "error", NULL);
    const char *word = json_get_string(root, "images_delivered",
                                       "none");
    double ec = json_get_number(root, "exit_code", 0);
    const Json *tr = json_get(root, "truncated");
    int truncated = (tr && tr->type == JSON_BOOL && tr->boolean)
                        ? 1 : 0;
    done->text = dup_str(text);
    done->images_delivered = remote_images_enum(word);
    if (images_word_out && images_word_len)
        copy_str(images_word_out, images_word_len, word);
    if (truncated_out) *truncated_out = truncated;
    if (strcmp(state, "ok") == 0) {
        done->exit_code = (int)ec;
        done->stopped = 0;
        done->spawn_failed = 0;
    } else if (strcmp(state, "stopped") == 0) {
        done->exit_code = (int)ec;
        done->stopped = 1;
        done->spawn_failed = 0;
    } else if (strcmp(state, "driver_gone") == 0) {
        done->exit_code = (int)ec != 0 ? (int)ec : -1;
        done->spawn_failed = 0;
        snprintf(done->error, sizeof done->error, "%s",
                 error && *error
                     ? error
                     : "the endpoint's driver process exited "
                       "during this turn");
    } else if (strcmp(state, "tools_down") == 0) {
        /* Section 3.7: v1 never emits this as a turn state; if a
         * future strict mode does, it maps as an error, plainly. */
        done->exit_code = (int)ec != 0 ? (int)ec : -1;
        done->spawn_failed = 0;
        snprintf(done->error, sizeof done->error, "%s",
                 error && *error
                     ? error
                     : "the endpoint's Tether tool connection "
                       "went down");
    } else { /* "error" and anything unrecognized: fail closed */
        done->exit_code = (int)ec;
        done->spawn_failed = ack_empty ? 1 : 0;
        if (error && *error)
            snprintf(done->error, sizeof done->error, "%s", error);
        else if (ack_empty)
            snprintf(done->error, sizeof done->error,
                     "The bench endpoint is connected, but no "
                     "agent driver is configured on the bench. "
                     "Chat has nowhere to land yet: set "
                     "driver_command in the bridge config.");
    }
    if (ack_empty && strcmp(state, "error") != 0) {
        /* The empty-seat ack path completes as a spawn failure
         * whatever the done's state claims (section 4.1). */
        done->spawn_failed = 1;
        if (!done->error[0])
            snprintf(done->error, sizeof done->error,
                     "The bench endpoint is connected, but no "
                     "agent driver is configured on the bench.");
    }
    json_free(root);
    if (out) *out = done;
    else {
        free(done->text);
        free(done);
    }
    return 1;
}

/* ---------- frame building ---------- */

char *remote_core_build_config_frame(int chat_port,
                                     const char *remote_host) {
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"v\":1,\"type\":\"chat/config\",\"chat_port\":%d",
              chat_port > 0 ? chat_port : 8738);
    if (remote_host && *remote_host) {
        sb_puts(&sb, ",\"remote_host\":");
        sb_put_json_string(&sb, remote_host);
    }
    sb_puts(&sb, "}");
    return sb.buf;
}

char *remote_core_build_hello_frame(void) {
    return dup_str("{\"v\":1,\"type\":\"chat/hello\"}");
}

int remote_core_begin_turn(RemoteCore *core, const char *turn_id,
                           const char *session_id,
                           const char *text,
                           const char *images_array_json,
                           char **frame_out) {
    if (frame_out) *frame_out = NULL;
    if (!text || !*text) return AGENT_BAD_ARGS;
    if (core->running) return AGENT_BUSY;
    copy_str(core->turn_id, sizeof core->turn_id,
             turn_id ? turn_id : "");
    copy_str(core->session_id, sizeof core->session_id,
             session_id ? session_id : "");
    core->running = 1;
    core->stopped = 0;
    core->ack_driver_empty = 0;
    core->turn_images_delivered = AGENT_IMAGES_NONE;
    remote_splitter_reset(&core->splitter);
    core->accum_len = 0;
    if (core->accum) core->accum[0] = '\0';
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/turn\",\"turn_id\":");
    sb_put_json_string(&sb, core->turn_id);
    sb_puts(&sb, ",\"session_id\":");
    sb_put_json_string(&sb, core->session_id);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text);
    if (images_array_json && *images_array_json) {
        sb_puts(&sb, ",\"images\":");
        sb_puts(&sb, images_array_json);
    }
    sb_puts(&sb, "}");
    if (frame_out) *frame_out = sb.buf;
    else sb_free(&sb);
    return AGENT_OK;
}

char *remote_core_build_stop_frame(RemoteCore *core) {
    if (!core->running) return NULL;
    core->stopped = 1;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/stop\",\"turn_id\":");
    sb_put_json_string(&sb, core->turn_id);
    sb_puts(&sb, "}");
    return sb.buf;
}

/* ---------- frame handling ---------- */

typedef struct {
    RemoteCore *core;
    const RemoteSink *sink;
    unsigned gen;
} ChunkCtx;

static void chunk_emit(void *vctx, const char *line) {
    ChunkCtx *ctx = (ChunkCtx *)vctx;
    accum_add_line(ctx->core, line);
    if (ctx->sink && ctx->sink->line)
        ctx->sink->line(ctx->sink->ctx, dup_str(line), ctx->gen);
}

static void sink_activity(const RemoteSink *sink, unsigned gen,
                          const char *text) {
    if (sink && sink->activity)
        sink->activity(sink->ctx, dup_str(text), gen);
}

/* The app's own closing note for a turn Leg B dropped (section
 * 3.7): app-originated UI honesty, never a synthesized endpoint
 * reply. */
static void close_turn_legb_lost(RemoteCore *core,
                                 const RemoteSink *sink,
                                 unsigned gen) {
    MtAgentDone *done = new_done();
    if (!done) {
        core->running = 0;
        return;
    }
    /* Flush any held partial line into the record first. */
    ChunkCtx ctx;
    ctx.core = core;
    ctx.sink = sink;
    ctx.gen = gen;
    remote_splitter_flush(&core->splitter, chunk_emit, &ctx);
    done->text = dup_str(core->accum ? core->accum : "");
    done->exit_code = -1;
    done->stopped = core->stopped;
    done->spawn_failed = 0;
    done->images_delivered = core->turn_images_delivered;
    snprintf(done->error, sizeof done->error,
             "connection to the bench endpoint lost during this "
             "turn; the partial reply above is all that arrived");
    finish_with_done(core, done, sink, gen);
}

int remote_core_handle_frame(RemoteCore *core, const char *line,
                             unsigned gen, const RemoteSink *sink,
                             uint64_t now_ms) {
    if (!line) return 0;
    if (gen != core->generation) return 0; /* stale: drop */
    char perr[128];
    Json *root = json_parse(line, perr, sizeof perr);
    if (!root) return 0;
    const char *type = json_get_string(root, "type", NULL);
    if (!type) {
        json_free(root);
        return 0;
    }
    int consumed = 1;

    if (strcmp(type, "chat/status") == 0) {
        const char *bridge = json_get_string(root, "bridge", NULL);
        const char *prev = core->info.bridge;
        int was_connected = strcmp(prev, "connected") == 0;
        if (bridge) {
            int now_waiting = strcmp(bridge, "waiting") == 0 ||
                              strcmp(bridge, "gone") == 0;
            int was_waiting = strcmp(prev, "waiting") == 0 ||
                              strcmp(prev, "gone") == 0 ||
                              prev[0] == '\0';
            if (now_waiting && !was_waiting)
                core->waiting_since_ms = now_ms;
            copy_str(core->info.bridge, sizeof core->info.bridge,
                     bridge);
        }
        const char *ep = json_get_string(root, "endpoint_id", NULL);
        if (ep) copy_str(core->info.endpoint_id,
                         sizeof core->info.endpoint_id, ep);
        const Json *dc = json_get(root, "driver_configured");
        if (dc && dc->type == JSON_BOOL)
            core->info.driver_configured = dc->boolean;
        /* Coordinator integration (Phase 3): chatd now relays
         * the hello's driver mode/class and tool count inside
         * chat/status, so the READY text can name them in the
         * real span too, not only in the harness. */
        const char *dm = json_get_string(root, "driver_mode", NULL);
        if (dm) copy_str(core->info.driver_mode,
                         sizeof core->info.driver_mode, dm);
        const char *dcl = json_get_string(root, "driver_class", NULL);
        if (dcl) copy_str(core->info.driver_class,
                          sizeof core->info.driver_class, dcl);
        double tc = json_get_number(root, "tools_count", -1);
        if (tc >= 0) core->info.tools_count = (int)tc;
        const char *tl = json_get_string(root, "tools_leg", NULL);
        if (tl) copy_str(core->info.tools_leg,
                         sizeof core->info.tools_leg, tl);
        const char *detail = json_get_string(root, "detail", NULL);
        if (detail) copy_str(core->info.detail,
                             sizeof core->info.detail, detail);
        if (core->running && was_connected &&
            bridge && strcmp(bridge, "gone") == 0)
            close_turn_legb_lost(core, sink, gen);
    } else if (strcmp(type, "chat/hello") == 0) {
        /* A bridge hello seen directly (chatd consumes it in the
         * real span and folds it into chat/status; the core also
         * accepts it so the harness's doubles can drive the full
         * field set, including driver mode/class and the tool
         * count that chat/status does not carry). */
        const char *ep = json_get_string(root, "endpoint_id", NULL);
        if (ep) copy_str(core->info.endpoint_id,
                         sizeof core->info.endpoint_id, ep);
        const Json *driver = json_get(root, "driver");
        if (driver && driver->type == JSON_OBJECT) {
            const Json *conf = json_get(driver, "configured");
            if (conf && conf->type == JSON_BOOL)
                core->info.driver_configured = conf->boolean;
            copy_str(core->info.driver_mode,
                     sizeof core->info.driver_mode,
                     json_get_string(driver, "mode", ""));
            copy_str(core->info.driver_class,
                     sizeof core->info.driver_class,
                     json_get_string(driver, "class", ""));
        }
        const Json *tools = json_get(root, "tools");
        if (tools && tools->type == JSON_OBJECT) {
            copy_str(core->info.tools_leg,
                     sizeof core->info.tools_leg,
                     json_get_string(tools, "leg", ""));
            double count = json_get_number(tools, "count", -1);
            core->info.tools_count = (int)count;
        }
        if (core->info.bridge[0] == '\0' ||
            strcmp(core->info.bridge, "waiting") == 0)
            copy_str(core->info.bridge, sizeof core->info.bridge,
                     "connected");
    } else if (strcmp(type, "chat/turn_ack") == 0) {
        const char *driver = json_get_string(root, "driver", NULL);
        if (driver && strcmp(driver, "empty") == 0)
            core->ack_driver_empty = 1;
    } else if (strcmp(type, "chat/chunk") == 0) {
        if (core->running) {
            const char *text = json_get_string(root, "text", "");
            ChunkCtx ctx;
            ctx.core = core;
            ctx.sink = sink;
            ctx.gen = gen;
            remote_splitter_feed(&core->splitter, text,
                                 strlen(text), chunk_emit, &ctx);
        }
    } else if (strcmp(type, "chat/activity") == 0) {
        const char *text = json_get_string(root, "text", "");
        sink_activity(sink, gen, text);
    } else if (strcmp(type, "chat/tool_call") == 0) {
        const char *summary = json_get_string(root, "summary", "");
        char buf[1024];
        snprintf(buf, sizeof buf, "tool: %s", summary);
        sink_activity(sink, gen, buf);
    } else if (strcmp(type, "chat/tool_result") == 0) {
        const char *summary = json_get_string(root, "summary", "");
        const Json *ie = json_get(root, "is_error");
        int is_error = (ie && ie->type == JSON_BOOL && ie->boolean)
                           ? 1 : 0;
        char buf[1024];
        snprintf(buf, sizeof buf, "%s: %s",
                 is_error ? "tool error" : "tool result", summary);
        sink_activity(sink, gen, buf);
        const char *text = json_get_string(root, "text", NULL);
        if (text && strlen(text) <= 2048 && *text) {
            /* The full result text follows as further activity
             * lines when short (section 4.1). */
            const char *p = text;
            while (*p) {
                const char *eol = strchr(p, '\n');
                size_t n = eol ? (size_t)(eol - p) : strlen(p);
                if (n >= sizeof buf) n = sizeof buf - 1;
                memcpy(buf, p, n);
                buf[n] = '\0';
                if (n && buf[n - 1] == '\r') buf[n - 1] = '\0';
                sink_activity(sink, gen, buf);
                if (!eol) break;
                p = eol + 1;
            }
        }
        const Json *image = json_get(root, "image");
        if (image && image->type == JSON_OBJECT) {
            const char *name = json_get_string(image, "name",
                                               "image");
            snprintf(buf, sizeof buf, "tool result image: %s",
                     name);
            sink_activity(sink, gen, buf);
            core_save_tool_image(core, sink, gen, image);
        }
    } else if (strcmp(type, "chat/done") == 0) {
        if (core->running) {
            /* Flush the held partial line before completing. */
            ChunkCtx ctx;
            ctx.core = core;
            ctx.sink = sink;
            ctx.gen = gen;
            remote_splitter_flush(&core->splitter, chunk_emit,
                                  &ctx);
            MtAgentDone *done = NULL;
            char word[16];
            int truncated = 0;
            if (remote_done_from_frame(line, core->ack_driver_empty,
                                       &done, word, sizeof word,
                                       &truncated)) {
                copy_str(core->info.last_images_word,
                         sizeof core->info.last_images_word, word);
                core->info.last_done_truncated = truncated;
                if (core->stopped && !done->stopped) {
                    /* A stop the bridge raced past still reads as
                     * this turn's outcome only when the bridge
                     * says stopped; the core does not rewrite the
                     * endpoint's record. */
                }
                finish_with_done(core, done, sink, gen);
            }
        }
    } else if (strcmp(type, "chat/pong") == 0 ||
               strcmp(type, "chat/peer") == 0 ||
               strcmp(type, "chat/error") == 0) {
        /* Liveness and protocol errors need no window message;
         * chat/error codes the app must act on (busy and
         * no_such_turn) cannot occur against this sender, which
         * already gates both. Consumed and dropped, plainly. */
        consumed = 1;
    } else {
        consumed = 0;
    }
    json_free(root);
    return consumed;
}

void remote_core_chatd_exited(RemoteCore *core, int exit_code,
                              const RemoteSink *sink, unsigned gen) {
    if (gen != 0 && gen != core->generation) return;
    core->chatd_up = 0;
    core->info.chatd_deaths++;
    if (core->info.chatd_deaths >= 2) core->refuse_sends = 1;
    copy_str(core->info.bridge, sizeof core->info.bridge, "");
    if (core->refuse_sends)
        copy_str(core->info.detail, sizeof core->info.detail,
                 "tether-chatd exited twice in one run; reconnect "
                 "to try again");
    if (core->running) {
        MtAgentDone *done = new_done();
        if (!done) {
            core->running = 0;
            return;
        }
        ChunkCtx ctx;
        ctx.core = core;
        ctx.sink = sink;
        ctx.gen = gen;
        remote_splitter_flush(&core->splitter, chunk_emit, &ctx);
        done->text = dup_str(core->accum ? core->accum : "");
        done->exit_code = -1;
        done->stopped = core->stopped;
        done->spawn_failed = 1;
        done->images_delivered = core->turn_images_delivered;
        snprintf(done->error, sizeof done->error,
                 "the chat rendezvous exited during this turn");
        finish_with_done(core, done, sink, gen);
    } else if (sink && sink->gone) {
        sink->gone(sink->ctx, exit_code, gen);
    }
}

/* ================= Win32 transport ================= */
#ifdef _WIN32

#include "config.h"
#include "../server/core.h" /* tether_data_dir */

/* One worker thread owns chatd's pipes and the frame parser
 * (tether.c's discipline). Writes to chatd's stdin are serialized
 * by a critical section; the generation counter is the core's. */
typedef struct {
    HWND notify;
    PROCESS_INFORMATION pi;
    int have_process;
    HANDLE stdin_wr;
    HANDLE stdout_thread;
    HANDLE waiter_thread;
    CRITICAL_SECTION cs;
    CRITICAL_SECTION write_cs;
    int cs_ready;
    volatile LONG shutting_down;
    DWORD spawn_error;
    RemoteCore core;
    int core_ready;
    unsigned turn_counter;
} Remote;

static Remote g;

static uint64_t now_ms(void) {
    return (uint64_t)GetTickCount64();
}

/* ---------- window sink: core payloads become window messages
 * with agent.h's ownership, dropped when the generation moved
 * on or the window is shutting down. ---------- */

static void win_sink_line(void *ctx, char *heap_line, unsigned gen) {
    (void)ctx;
    (void)gen;
    if (g.notify && !g.shutting_down)
        PostMessageW(g.notify, WM_AGENT_LINE, 0, (LPARAM)heap_line);
    else
        free(heap_line);
}

static void win_sink_activity(void *ctx, char *heap_line, unsigned gen) {
    (void)ctx;
    (void)gen;
    if (g.notify && !g.shutting_down)
        PostMessageW(g.notify, WM_AGENT_ACTIVITY, 0,
                     (LPARAM)heap_line);
    else
        free(heap_line);
}

static void win_sink_done(void *ctx, MtAgentDone *done, unsigned gen) {
    (void)ctx;
    (void)gen;
    if (g.notify && !g.shutting_down)
        PostMessageW(g.notify, WM_AGENT_DONE, 0, (LPARAM)done);
    else {
        free(done->text);
        free(done);
    }
}

static void win_sink_gone(void *ctx, int exit_code, unsigned gen) {
    (void)ctx;
    if (g.notify && !g.shutting_down)
        PostMessageW(g.notify, WM_AGENT_GONE, (WPARAM)exit_code,
                     (LPARAM)gen);
}

static void win_sink_image(void *ctx, RemoteImage *image,
                           unsigned gen) {
    (void)ctx;
    (void)gen; /* images are turn-scoped by their temp name; the
                * window applies its own staleness rules */
    if (g.notify && !g.shutting_down) {
        if (!PostMessageW(g.notify, WM_AGENT_IMAGE, 0,
                          (LPARAM)image)) {
            free(image->name);
            free(image->temp_path);
            free(image);
        }
    } else {
        free(image->name);
        free(image->temp_path);
        free(image);
    }
}

static RemoteSink window_sink(void) {
    RemoteSink s;
    s.ctx = NULL;
    s.line = win_sink_line;
    s.activity = win_sink_activity;
    s.done = win_sink_done;
    s.gone = win_sink_gone;
    s.image = win_sink_image;
    return s;
}

/* ---------- configuration ---------- */

/* Presence of the chat pairing token: the file exists in the
 * data directory and holds at least one non-whitespace byte.
 * The value is never stored, copied, or compared here. */
static int chat_token_is_set(void) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    char path[TETHER_PATH_MAX];
    snprintf(path, sizeof path, "%s/chat-token.txt", dir);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int set = 0;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            set = 1;
            break;
        }
    }
    fclose(f);
    return set;
}

static void refresh_configured(void) {
    char target[128];
    int have_target = mt_config_get("remote_target", target,
                                    sizeof target) &&
                      target[0] != '\0';
    if (!mt_config_get("remote_target", target, sizeof target))
        copy_str(target, sizeof target, "bench"); /* 4.2 default */
    remote_core_set_target(&g.core, target);
    g.core.configured = (have_target || target[0] != '\0') &&
                        chat_token_is_set();
    /* remote_target's documented default is "bench", so an absent
     * key still names a target; configuration then rests on the
     * token's presence alone. An explicitly emptied target cannot
     * be written through mt_config_set (empty removes the key),
     * which the integration note states plainly. */
}

static void ensure_core(void) {
    if (!g.cs_ready) {
        InitializeCriticalSection(&g.cs);
        InitializeCriticalSection(&g.write_cs);
        g.cs_ready = 1;
    }
    if (!g.core_ready) {
        remote_core_init(&g.core);
        /* Tool-result images land in the data directory as temp
         * files; the window moves them beside the session. */
        char dir[TETHER_PATH_MAX];
        tether_data_dir(dir, sizeof dir);
        remote_core_set_image_inbox(&g.core, dir);
        g.core_ready = 1;
    }
    refresh_configured();
}

/* ---------- chatd pipes ---------- */

static int write_frame(const char *frame) {
    if (!g.stdin_wr || !frame) return 0;
    EnterCriticalSection(&g.write_cs);
    const char *p = frame;
    size_t n = strlen(frame);
    int ok = 1;
    while (n > 0) {
        DWORD w = 0;
        if (!WriteFile(g.stdin_wr, p, (DWORD)n, &w, NULL)) {
            ok = 0;
            break;
        }
        p += w;
        n -= (size_t)w;
    }
    if (ok) {
        DWORD w = 0;
        if (!WriteFile(g.stdin_wr, "\n", 1, &w, NULL)) ok = 0;
    }
    LeaveCriticalSection(&g.write_cs);
    return ok;
}

/* The reader thread: owns chatd's stdout, splits it into lines,
 * and feeds each line to the core under the spawn generation. */
typedef struct {
    HANDLE read_end;
    unsigned gen;
} RemoteReaderArgs;

static DWORD WINAPI remote_reader_main(LPVOID param) {
    RemoteReaderArgs *args = (RemoteReaderArgs *)param;
    HANDLE rd = args->read_end;
    unsigned gen = args->gen;
    free(args);
    char chunk[8192];
    char *line = NULL;
    size_t len = 0, cap = 0;
    RemoteSink sink = window_sink();
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(rd, chunk, sizeof chunk, &n, NULL) || n == 0)
            break;
        for (DWORD i = 0; i < n; i++) {
            char c = chunk[i];
            if (c == '\n') {
                if (len && line[len - 1] == '\r') len--;
                if (len + 1 > cap) {
                    char *next = (char *)realloc(line, (len + 1) * 2);
                    if (!next) { free(line); line = NULL; len = cap = 0; break; }
                    line = next;
                    cap = (len + 1) * 2;
                }
                if (line) {
                    line[len] = '\0';
                    EnterCriticalSection(&g.cs);
                    remote_core_handle_frame(&g.core, line, gen,
                                             &sink, now_ms());
                    LeaveCriticalSection(&g.cs);
                }
                len = 0;
            } else {
                if (len + 2 > cap) {
                    size_t ncap = cap ? cap * 2 : 8192;
                    char *next = (char *)realloc(line, ncap);
                    if (!next) { free(line); line = NULL; len = cap = 0; break; }
                    line = next;
                    cap = ncap;
                }
                if (line) line[len++] = c;
            }
        }
    }
    free(line);
    CloseHandle(rd);
    return 0;
}

static DWORD WINAPI remote_waiter_main(LPVOID param) {
    (void)param;
    WaitForSingleObject(g.pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(g.pi.hProcess, &code);
    if (g.stdout_thread)
        WaitForSingleObject(g.stdout_thread, 2000);
    RemoteSink sink = window_sink();
    EnterCriticalSection(&g.cs);
    unsigned gen = g.core.generation;
    int was_up = g.core.chatd_up;
    if (was_up && !g.shutting_down)
        remote_core_chatd_exited(&g.core, (int)code, &sink, gen);
    LeaveCriticalSection(&g.cs);
    if (g.stdin_wr) {
        CloseHandle(g.stdin_wr);
        g.stdin_wr = NULL;
    }
    CloseHandle(g.pi.hProcess);
    CloseHandle(g.pi.hThread);
    g.have_process = 0;
    return 0;
}

/* Resolve the chatd path: remote_chatd_command when set, else
 * tether-chatd.exe beside the app executable (tether.c's rule). */
static int chatd_path(wchar_t *out, size_t out_len) {
    char configured[1024];
    if (mt_config_get("remote_chatd_command", configured,
                      sizeof configured) && configured[0]) {
        if (!MultiByteToWideChar(CP_UTF8, 0, configured, -1, out,
                                 (int)out_len))
            return 0;
        return 1;
    }
    wchar_t exe_path[1024];
    DWORD pn = GetModuleFileNameW(NULL, exe_path, 1024);
    if (pn == 0 || pn >= 1024) return 0;
    wchar_t *slash = wcsrchr(exe_path, L'\\');
    if (slash) slash[1] = L'\0';
    _snwprintf(out, out_len, L"%stether-chatd.exe", exe_path);
    out[out_len - 1] = L'\0';
    return 1;
}

/* Spawn chatd and send chat/config then chat/hello on Leg A.
 * Returns 1 on success; on failure g.spawn_error carries the
 * Windows error (0 for a plain not-found). */
static int spawn_chatd(void) {
    wchar_t path[1100];
    if (!chatd_path(path, 1100)) {
        g.spawn_error = 0;
        return 0;
    }
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        g.spawn_error = 0;
        return 0;
    }
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;
    HANDLE in_rd = NULL, in_wr = NULL, out_rd = NULL, out_wr = NULL;
    if (!CreatePipe(&in_rd, &in_wr, &sa, 0) ||
        !CreatePipe(&out_rd, &out_wr, &sa, 0)) {
        if (in_rd) CloseHandle(in_rd);
        if (in_wr) CloseHandle(in_wr);
        if (out_rd) CloseHandle(out_rd);
        if (out_wr) CloseHandle(out_wr);
        g.spawn_error = GetLastError();
        return 0;
    }
    SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_rd;
    si.hStdOutput = out_wr;
    si.hStdError = nul ? nul : out_wr;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(path, NULL, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si,
                                  &pi);
    DWORD err = started ? 0 : GetLastError();
    CloseHandle(in_rd);
    CloseHandle(out_wr);
    if (nul) CloseHandle(nul);
    if (!started) {
        CloseHandle(in_wr);
        CloseHandle(out_rd);
        g.spawn_error = err;
        return 0;
    }
    g.pi = pi;
    g.have_process = 1;
    g.stdin_wr = in_wr;

    EnterCriticalSection(&g.cs);
    unsigned gen = remote_core_bump_generation(&g.core);
    remote_core_note_transport_start(&g.core, now_ms());
    LeaveCriticalSection(&g.cs);

    RemoteReaderArgs *ra = (RemoteReaderArgs *)malloc(sizeof *ra);
    if (ra) {
        ra->read_end = out_rd;
        ra->gen = gen;
        g.stdout_thread = CreateThread(NULL, 0, remote_reader_main,
                                       ra, 0, NULL);
    }
    HANDLE waiter = CreateThread(NULL, 0, remote_waiter_main, NULL,
                                 0, NULL);
    if (waiter) CloseHandle(waiter);

    /* Leg A opening: chat/config, then chat/hello (section 3.4).
     * No chat_token is ever sent by this module: rotation arrives
     * through the Settings surface's own chat/config (section
     * 4.5), and the token file chatd already reads is the normal
     * path. */
    char host[64];
    if (!mt_config_get("remote_host", host, sizeof host))
        host[0] = '\0';
    long port = mt_config_get_long("remote_port", 8738);
    char *cfg = remote_core_build_config_frame((int)port,
                                               host[0] ? host : NULL);
    if (cfg) {
        write_frame(cfg);
        free(cfg);
    }
    char *hello = remote_core_build_hello_frame();
    if (hello) {
        write_frame(hello);
        free(hello);
    }
    return 1;
}

static void stop_chatd_handles(void) {
    if (g.stdin_wr) {
        /* Closing chatd's stdin is its clean shutdown signal. */
        CloseHandle(g.stdin_wr);
        g.stdin_wr = NULL;
    }
    if (g.have_process) {
        if (WaitForSingleObject(g.pi.hProcess, 800) == WAIT_TIMEOUT)
            TerminateProcess(g.pi.hProcess, 0);
    }
    if (g.stdout_thread) {
        CloseHandle(g.stdout_thread);
        g.stdout_thread = NULL;
    }
}

/* ---------- base64 for image carriage (section 3.6) ---------- */

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char *b64_encode(const unsigned char *data, size_t len) {
    size_t out_len = ((len + 2) / 3) * 4;
    char *out = (char *)malloc(out_len + 1);
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned a = data[i];
        unsigned b = i + 1 < len ? data[i + 1] : 0;
        unsigned c = i + 2 < len ? data[i + 2] : 0;
        out[o++] = B64[a >> 2];
        out[o++] = B64[((a & 3) << 4) | (b >> 4)];
        out[o++] = i + 1 < len ? B64[((b & 15) << 2) | (c >> 6)] : '=';
        out[o++] = i + 2 < len ? B64[c & 63] : '=';
    }
    out[o] = '\0';
    return out;
}

static const char *mime_for_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (_stricmp(dot, ".png") == 0) return "image/png";
    if (_stricmp(dot, ".jpg") == 0 || _stricmp(dot, ".jpeg") == 0)
        return "image/jpeg";
    if (_stricmp(dot, ".gif") == 0) return "image/gif";
    if (_stricmp(dot, ".bmp") == 0) return "image/bmp";
    return "application/octet-stream";
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '\\');
    const char *fwd = strrchr(path, '/');
    if (fwd && (!slash || fwd > slash)) slash = fwd;
    return slash ? slash + 1 : path;
}

/* Build the images array JSON for a turn, enforcing section
 * 3.6's caps (4 MiB per image, 8 MiB per turn, decoded bytes).
 * Returns a heap array text, "[]" for no images, or NULL when
 * the caps are exceeded or a file cannot be read: the turn is
 * then not sent remotely at all (remote_start fails it). */
static char *build_images_array(const char *const *image_paths,
                                int image_count) {
    if (!image_paths || image_count <= 0) return dup_str("[]");
    StrBuf sb;
    sb_init(&sb);
    sb_putc(&sb, '[');
    size_t total = 0;
    for (int i = 0; i < image_count; i++) {
        FILE *f = fopen(image_paths[i], "rb");
        if (!f) {
            sb_free(&sb);
            return NULL;
        }
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size < 0 || (size_t)size > 4u * 1024u * 1024u) {
            fclose(f);
            sb_free(&sb);
            return NULL;
        }
        total += (size_t)size;
        if (total > 8u * 1024u * 1024u) {
            fclose(f);
            sb_free(&sb);
            return NULL;
        }
        unsigned char *bytes = (unsigned char *)malloc(
            size > 0 ? (size_t)size : 1);
        if (!bytes) {
            fclose(f);
            sb_free(&sb);
            return NULL;
        }
        size_t got = fread(bytes, 1, (size_t)size, f);
        fclose(f);
        char *enc = b64_encode(bytes, got);
        free(bytes);
        if (!enc) {
            sb_free(&sb);
            return NULL;
        }
        if (i) sb_putc(&sb, ',');
        sb_puts(&sb, "{\"name\":");
        sb_put_json_string(&sb, base_name(image_paths[i]));
        sb_puts(&sb, ",\"mime\":");
        sb_put_json_string(&sb, mime_for_path(image_paths[i]));
        sb_puts(&sb, ",\"data\":");
        sb_put_json_string(&sb, enc);
        sb_putc(&sb, '}');
        free(enc);
    }
    sb_putc(&sb, ']');
    return sb.buf;
}

/* ---------- public API ---------- */

int remote_is_configured(void) {
    ensure_core();
    EnterCriticalSection(&g.cs);
    int ok = g.core.configured;
    LeaveCriticalSection(&g.cs);
    return ok;
}

void remote_not_configured_text(char *out, size_t out_len) {
    ensure_core();
    EnterCriticalSection(&g.cs);
    RemoteStatusInfo info;
    remote_core_status_info(&g.core, now_ms(), &info);
    LeaveCriticalSection(&g.cs);
    remote_status_text(info.status, &info, out, out_len);
}

RemoteStatus remote_status(void) {
    ensure_core();
    EnterCriticalSection(&g.cs);
    RemoteStatus st = remote_core_status(&g.core, now_ms());
    LeaveCriticalSection(&g.cs);
    return st;
}

void remote_get_status_info(RemoteStatusInfo *out) {
    ensure_core();
    EnterCriticalSection(&g.cs);
    remote_core_status_info(&g.core, now_ms(), out);
    LeaveCriticalSection(&g.cs);
}

unsigned remote_generation(void) {
    ensure_core();
    EnterCriticalSection(&g.cs);
    unsigned gen = g.core.generation;
    LeaveCriticalSection(&g.cs);
    return gen;
}

unsigned remote_connect(HWND notify) {
    ensure_core();
    g.notify = notify;
    InterlockedExchange(&g.shutting_down, 0);
    EnterCriticalSection(&g.cs);
    int up = g.core.chatd_up && g.have_process;
    LeaveCriticalSection(&g.cs);
    if (!up) {
        if (!spawn_chatd()) {
            EnterCriticalSection(&g.cs);
            copy_str(g.core.info.detail,
                     sizeof g.core.info.detail,
                     g.spawn_error
                         ? "Windows could not start tether-chatd.exe"
                         : "tether-chatd.exe was not found beside "
                           "the app or at remote_chatd_command");
            /* A spawn failure is a rendezvous failure, surfaced
             * through the status rather than a silent retry. It
             * is accounted like a chatd death for the two-death
             * rule only when a process actually died; a plain
             * not-found stays retryable by fixing the path, so it
             * does not consume the death budget. */
            LeaveCriticalSection(&g.cs);
            return 0;
        }
    } else {
        char *hello = remote_core_build_hello_frame();
        if (hello) {
            write_frame(hello);
            free(hello);
        }
    }
    EnterCriticalSection(&g.cs);
    unsigned gen = g.core.generation;
    LeaveCriticalSection(&g.cs);
    return gen;
}

int remote_start(HWND notify, const char *message_utf8,
                 const char *const *image_paths, int image_count) {
    if (!message_utf8 || !*message_utf8) return AGENT_BAD_ARGS;
    ensure_core();
    g.notify = notify;
    InterlockedExchange(&g.shutting_down, 0);
    EnterCriticalSection(&g.cs);
    int running = g.core.running;
    LeaveCriticalSection(&g.cs);
    if (running) return AGENT_BUSY;

    if (!remote_is_configured()) return AGENT_NOT_CONFIGURED;

    /* Ensure chatd is up (spawning it is this transport's job,
     * exactly as agent.c spawns its process). */
    EnterCriticalSection(&g.cs);
    int up = g.core.chatd_up && g.have_process;
    uint64_t started = g.core.transport_started_ms;
    LeaveCriticalSection(&g.cs);
    if (!up) {
        if (!spawn_chatd()) {
            /* Mirror agent.c: a spawn failure still completes
             * through WM_AGENT_DONE with spawn_failed. */
            EnterCriticalSection(&g.cs);
            g.core.running = 1;
            MtAgentDone *done = (MtAgentDone *)calloc(1,
                                                      sizeof *done);
            if (done) {
                done->exit_code = -1;
                done->spawn_failed = 1;
                done->text = dup_str("");
                snprintf(done->error, sizeof done->error,
                         "The chat rendezvous (tether-chatd) could "
                         "not start: %s. Remote chat is "
                         "unavailable; local mode is unaffected.",
                         g.spawn_error
                             ? "Windows could not start it"
                             : "tether-chatd.exe was not found "
                               "beside the app or at "
                               "remote_chatd_command");
                unsigned gen = g.core.generation;
                g.core.running = 0;
                win_sink_done(NULL, done, gen);
            } else {
                g.core.running = 0;
            }
            LeaveCriticalSection(&g.cs);
            return AGENT_OK;
        }
        started = now_ms();
    }

    /* Connect grace (section 4.4 state 3): a send attempted while
     * no bridge is connected waits out the remainder of the 10 s
     * grace from transport start, then refuses honestly. */
    for (;;) {
        EnterCriticalSection(&g.cs);
        int connected = strcmp(g.core.info.bridge, "connected") == 0;
        int refused = strcmp(g.core.info.bridge,
                             "auth_refused") == 0;
        LeaveCriticalSection(&g.cs);
        if (connected || refused) break;
        if (now_ms() - started >= REMOTE_CONNECT_GRACE_MS) break;
        Sleep(100);
    }

    EnterCriticalSection(&g.cs);
    int gate = remote_core_check_send(&g.core, now_ms());
    LeaveCriticalSection(&g.cs);
    if (gate != AGENT_OK) return gate;

    char *images = build_images_array(image_paths, image_count);
    if (!images) {
        /* Section 3.6: a turn whose images exceed the caps is
         * not sent remotely; the caller renders the refusal from
         * this code plus the status text path (see the note). */
        return AGENT_BAD_ARGS;
    }

    /* The session id is the app store's, read through config:
     * active_session is the only session identity main.c keeps,
     * and agent_start's signature carries none. */
    char session_id[64];
    if (!mt_config_get("active_session", session_id,
                       sizeof session_id))
        session_id[0] = '\0';

    SYSTEMTIME st;
    GetSystemTime(&st);
    unsigned counter = ++g.turn_counter;
    char turn_id[64];
    snprintf(turn_id, sizeof turn_id,
             "%04d%02d%02d-%02d%02d%02d-%04u",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
             st.wSecond, counter % 10000u);

    EnterCriticalSection(&g.cs);
    char *frame = NULL;
    int rc = remote_core_begin_turn(&g.core, turn_id, session_id,
                                    message_utf8, images, &frame);
    LeaveCriticalSection(&g.cs);
    free(images);
    if (rc != AGENT_OK) {
        free(frame);
        return rc;
    }
    if (!write_frame(frame)) {
        free(frame);
        /* The pipe died under the send: the waiter will complete
         * the turn through the core's chatd-exited path. */
        return AGENT_OK;
    }
    free(frame);
    return AGENT_OK;
}

void remote_stop(void) {
    ensure_core();
    EnterCriticalSection(&g.cs);
    char *frame = remote_core_build_stop_frame(&g.core);
    LeaveCriticalSection(&g.cs);
    if (frame) {
        /* chatd relays chat/stop at once, ahead of queued frames
         * (section 3.7); this write is the only queued item this
         * module ever has in flight. */
        write_frame(frame);
        free(frame);
    }
}

int remote_is_running(void) {
    ensure_core();
    EnterCriticalSection(&g.cs);
    int running = g.core.running;
    LeaveCriticalSection(&g.cs);
    return running;
}

void remote_shutdown(void) {
    ensure_core();
    InterlockedExchange(&g.shutting_down, 1);
    EnterCriticalSection(&g.cs);
    remote_core_bump_generation(&g.core);
    g.core.chatd_up = 0;
    LeaveCriticalSection(&g.cs);
    stop_chatd_handles();
    EnterCriticalSection(&g.cs);
    remote_core_destroy(&g.core);
    remote_core_init(&g.core);
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    remote_core_set_image_inbox(&g.core, dir);
    LeaveCriticalSection(&g.cs);
}

#endif /* _WIN32 */
