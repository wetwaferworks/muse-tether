/* test_remote.c - native tests for the Phase 3 remote transport
 * core (app/remote.c, docs/CHAT-SPAN.md sections 4 and 7.1).
 * Bench tooling, not part of the product.
 *
 * Default mode: unit tests - the frame parser and the chat/done
 * to MtAgentDone mapping (all five states, the images_delivered
 * mapping, truncated text), the status enum transitions driven
 * by scripted chat/status frames, chunk line splitting (a chunk
 * boundary inside a multi-byte UTF-8 sequence and inside a
 * line), and the generation drop of stale completions.
 *
 * Loopback mode: test_remote loopback <scenario>
 * Drives remote.c's core as chatd's Leg A client against a real
 * native tether-chatd (env CHATD_BIN, default ./build/tether-chatd)
 * on 127.0.0.1 with tests/bridge_double (env BRIDGE_DOUBLE_BIN,
 * default ./build/bridge_double) playing the bridge's Leg B
 * side. A recording sink stands in for the window: it asserts
 * message order and payload ownership (every heap payload the
 * core hands over is freed exactly once by the sink). Scenarios:
 * normal, stop, empty, auth, unreachable, notconfigured.
 *
 * Build:
 *   gcc -std=c17 -Wall -Wextra -O2 -o build/test_remote \
 *       tests/test_remote.c app/remote.c server/json.c
 *   gcc -std=c17 -Wall -Wextra -O2 -o build/bridge_double \
 *       tests/bridge_double.c server/json.c
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __unix__
#include <unistd.h> /* unlink/rmdir for the image-save check */
#endif

#include "../app/remote.h"
#include "../server/json.h"

static int failures = 0;
static int checks = 0;

static void check(int cond, const char *what) {
    checks++;
    if (cond) {
        printf("PASS: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* ---------- recording sink (the window stand-in) ---------- */

typedef struct {
    char events[16384]; /* one letter per event: L, A, D, G */
    char lines[32768];  /* recorded line/activity text, \n-joined */
    int line_count, activity_count, done_count, gone_count;
    int payloads_freed; /* heap payloads freed exactly once */
    MtAgentDone last_done; /* fields copied out before freeing */
    char last_done_text[8192];
    int last_gone_code;
} SinkRec;

static SinkRec rec;

static void rec_reset(void) {
    memset(&rec, 0, sizeof rec);
}

static void rec_event(char kind, const char *text) {
    size_t used = strlen(rec.events);
    if (used + 2 < sizeof rec.events) {
        rec.events[used] = kind;
        rec.events[used + 1] = '\0';
    }
    if (text) {
        size_t cur = strlen(rec.lines);
        snprintf(rec.lines + cur, sizeof rec.lines - cur, "%s\n",
                 text);
    }
}

static void sink_line(void *ctx, char *heap_line, unsigned gen) {
    (void)ctx;
    (void)gen;
    rec.line_count++;
    rec_event('L', heap_line);
    free(heap_line);
    rec.payloads_freed++;
}

static void sink_activity(void *ctx, char *heap_line, unsigned gen) {
    (void)ctx;
    (void)gen;
    rec.activity_count++;
    rec_event('A', heap_line);
    free(heap_line);
    rec.payloads_freed++;
}

static void sink_done(void *ctx, MtAgentDone *done, unsigned gen) {
    (void)ctx;
    (void)gen;
    rec.done_count++;
    rec_event('D', NULL);
    rec.last_done = *done;
    snprintf(rec.last_done_text, sizeof rec.last_done_text, "%s",
             done->text ? done->text : "");
    free(done->text);
    free(done);
    rec.payloads_freed++;
}

static void sink_gone(void *ctx, int exit_code, unsigned gen) {
    (void)ctx;
    (void)gen;
    rec.gone_count++;
    rec.last_gone_code = exit_code;
    rec_event('G', NULL);
}

static RemoteSink test_sink(void) {
    RemoteSink s;
    s.ctx = NULL;
    s.line = sink_line;
    s.activity = sink_activity;
    s.done = sink_done;
    s.gone = sink_gone;
    return s;
}

static char *chunk_frame(const char *turn_id, const char *text) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/chunk\",\"turn_id\":");
    sb_put_json_string(&sb, turn_id);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text);
    sb_puts(&sb, "}");
    return sb.buf;
}

static char *done_frame(const char *state, int exit_code,
                        const char *word, const char *text,
                        const char *error, int truncated) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/done\",\"turn_id\":\"t1\","
                 "\"session_id\":\"s1\",\"state\":");
    sb_put_json_string(&sb, state);
    sb_printf(&sb, ",\"exit_code\":%d,\"images_delivered\":",
              exit_code);
    sb_put_json_string(&sb, word);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text);
    if (error) {
        sb_puts(&sb, ",\"error\":");
        sb_put_json_string(&sb, error);
    }
    if (truncated) sb_puts(&sb, ",\"truncated\":true");
    sb_puts(&sb, "}");
    return sb.buf;
}

/* ---------- unit tests ---------- */

static void test_done_mapping(void) {
    MtAgentDone *d = NULL;
    char word[16];
    int truncated = 0;

    char *f = done_frame("ok", 0, "stdin", "hello world", NULL, 0);
    check(remote_done_from_frame(f, 0, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && d->exit_code == 0 && d->stopped == 0 &&
              d->spawn_failed == 0 &&
              d->images_delivered == AGENT_IMAGES_STDIN &&
              strcmp(d->text, "hello world") == 0 &&
              strcmp(word, "stdin") == 0 && truncated == 0,
          "done ok: fields, stdin images, full text");
    free(d->text); free(d); d = NULL;
    free(f);

    f = done_frame("error", 3, "none", "partial", "it broke", 0);
    check(remote_done_from_frame(f, 0, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && d->exit_code == 3 && d->spawn_failed == 0 &&
              strcmp(d->error, "it broke") == 0,
          "done error: exit code and plain error carried");
    free(d->text); free(d); d = NULL;
    free(f);

    f = done_frame("error", -1, "none", "", "seat empty", 0);
    check(remote_done_from_frame(f, 1, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && d->spawn_failed == 1,
          "done error after empty ack: spawn_failed (4.1 mapping)");
    free(d->text); free(d); d = NULL;
    free(f);

    f = done_frame("stopped", 0, "args", "half a reply", NULL, 0);
    check(remote_done_from_frame(f, 0, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && d->stopped == 1 &&
              d->images_delivered == AGENT_IMAGES_ARGS &&
              strcmp(d->text, "half a reply") == 0,
          "done stopped: stopped flag, partial text kept, args");
    free(d->text); free(d); d = NULL;
    free(f);

    f = done_frame("driver_gone", 0, "none", "mid sentence", NULL, 0);
    check(remote_done_from_frame(f, 0, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && d->exit_code == -1 && d->spawn_failed == 0 &&
              d->error[0] != '\0',
          "done driver_gone: nonzero exit, plain error filled");
    free(d->text); free(d); d = NULL;
    free(f);

    f = done_frame("tools_down", 0, "none", "", NULL, 0);
    check(remote_done_from_frame(f, 0, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && d->exit_code == -1 && d->error[0] != '\0',
          "done tools_down (future strict state): maps as error");
    free(d->text); free(d); d = NULL;
    free(f);

    f = done_frame("ok", 0, "blocks", "with a picture", NULL, 0);
    check(remote_done_from_frame(f, 0, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && d->images_delivered == AGENT_IMAGES_ARGS &&
              strcmp(word, "blocks") == 0,
          "images blocks: enum maps to AGENT_IMAGES_ARGS, word kept");
    free(d->text); free(d); d = NULL;
    free(f);

    check(remote_images_enum("none") == AGENT_IMAGES_NONE &&
              remote_images_enum("args") == AGENT_IMAGES_ARGS &&
              remote_images_enum("stdin") == AGENT_IMAGES_STDIN &&
              remote_images_enum("blocks") == AGENT_IMAGES_ARGS &&
              remote_images_enum("bogus") == AGENT_IMAGES_NONE,
          "images_delivered mapping, all words plus a bogus one");

    f = done_frame("ok", 0, "none", "cut off tex", NULL, 1);
    check(remote_done_from_frame(f, 0, &d, word, sizeof word,
                                 &truncated) == 1 &&
              d && truncated == 1 &&
              strcmp(d->text, "cut off tex") == 0,
          "done truncated: flag surfaced, text as delivered");
    free(d->text); free(d); d = NULL;
    free(f);

    check(remote_done_from_frame("{\"v\":1,\"type\":\"chat/chunk\"}",
                                 0, &d, word, sizeof word,
                                 &truncated) == 0 && d == NULL,
          "a non-done frame is not a done");
    check(remote_done_from_frame("not json", 0, &d, word,
                                 sizeof word, &truncated) == 0,
          "a malformed frame is not a done");
}

static void feed_status(RemoteCore *core, const char *frame,
                        uint64_t now) {
    RemoteSink s = test_sink();
    remote_core_handle_frame(core, frame, core->generation, &s, now);
}

static void test_status_transitions(void) {
    RemoteCore core;
    remote_core_init(&core);
    remote_core_set_target(&core, "bench");
    check(remote_core_status(&core, 0) ==
              REMOTE_STATUS_NOT_CONFIGURED,
          "status: unconfigured core reads NOT_CONFIGURED");
    check(remote_core_check_send(&core, 0) == AGENT_NOT_CONFIGURED,
          "gate: unconfigured core refuses NOT_CONFIGURED");

    core.configured = 1;
    remote_core_note_transport_start(&core, 1000);
    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/status\",\"bridge\":"
                "\"waiting\",\"endpoint_id\":\"\",\"driver_"
                "configured\":false,\"tools_leg\":\"down\"}",
                1500);
    check(remote_core_status(&core, 1500) ==
              REMOTE_STATUS_CONNECTING,
          "status: waiting inside the grace reads CONNECTING");
    check(remote_core_status(&core, 1000 + 10001) ==
              REMOTE_STATUS_UNREACHABLE,
          "status: waiting past the 10 s grace reads UNREACHABLE");
    check(remote_core_check_send(&core, 1000 + 10001) ==
              REMOTE_UNREACHABLE,
          "gate: unreachable send returns REMOTE_UNREACHABLE");

    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/status\",\"bridge\":"
                "\"auth_refused\",\"endpoint_id\":\"\","
                "\"driver_configured\":false,\"tools_leg\":\"down\"}",
                12000);
    check(remote_core_status(&core, 12000) ==
              REMOTE_STATUS_AUTH_REFUSED,
          "status: auth_refused frame reads AUTH_REFUSED");
    check(remote_core_check_send(&core, 12000) ==
              REMOTE_AUTH_REFUSED,
          "gate: auth-refused send returns REMOTE_AUTH_REFUSED");

    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/status\",\"bridge\":"
                "\"connected\",\"endpoint_id\":\"bench\","
                "\"driver_configured\":false,\"tools_leg\":\"up\"}",
                13000);
    check(remote_core_status(&core, 13000) ==
              REMOTE_STATUS_DRIVER_EMPTY,
          "status: connected, driver unconfigured, reads DRIVER_EMPTY");
    check(remote_core_check_send(&core, 13000) == AGENT_OK,
          "gate: driver-empty sends proceed (ack then done error)");

    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/status\",\"bridge\":"
                "\"connected\",\"endpoint_id\":\"other\","
                "\"driver_configured\":true,\"tools_leg\":\"up\"}",
                14000);
    check(remote_core_status(&core, 14000) ==
              REMOTE_STATUS_TARGET_MISMATCH,
          "status: a different endpoint_id reads TARGET_MISMATCH");
    check(remote_core_check_send(&core, 14000) ==
              REMOTE_UNREACHABLE,
          "gate: target mismatch refuses with REMOTE_UNREACHABLE");

    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/status\",\"bridge\":"
                "\"connected\",\"endpoint_id\":\"bench\","
                "\"driver_configured\":true,\"tools_leg\":\"down\"}",
                15000);
    check(remote_core_status(&core, 15000) ==
              REMOTE_STATUS_TOOLS_DOWN,
          "status: connected, tools down, reads TOOLS_DOWN");
    check(remote_core_check_send(&core, 15000) == AGENT_OK,
          "gate: tools-down sends proceed (chat continues tool-less)");

    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/hello\",\"endpoint_id\":"
                "\"bench\",\"driver\":{\"configured\":true,\"mode\":"
                "\"session\",\"class\":\"mcp\"},\"tools\":{\"leg\":"
                "\"up\",\"count\":9}}",
                16000);
    check(remote_core_status(&core, 16000) == REMOTE_STATUS_READY,
          "status: hello with driver and tools up reads READY");
    RemoteStatusInfo info;
    remote_core_status_info(&core, 16000, &info);
    char text[512];
    remote_status_text(info.status, &info, text, sizeof text);
    check(strstr(text, "endpoint 'bench'") != NULL &&
              strstr(text, "session/mcp") != NULL &&
              strstr(text, "(9)") != NULL,
          "status text: READY names endpoint, driver, tool count");
    remote_core_destroy(&core);
}

static void test_chunk_splitting(void) {
    RemoteCore core;
    remote_core_init(&core);
    core.configured = 1;
    rec_reset();
    RemoteSink s = test_sink();
    char *frame = NULL;
    check(remote_core_begin_turn(&core, "t1", "s1", "hi", NULL,
                                 &frame) == AGENT_OK &&
              frame && strstr(frame, "\"chat/turn\"") != NULL,
          "begin turn builds a chat/turn frame");
    free(frame);

    /* "first <snowman> line\nsecond line" delivered in three
     * chunks: the snowman (E2 98 83) is split after its first
     * byte, and "second" is split inside the line. */
    char frag1[32];
    snprintf(frag1, sizeof frag1, "first \xe2");
    char *c1 = chunk_frame("t1", frag1);
    remote_core_handle_frame(&core, c1, core.generation, &s, 0);
    free(c1);
    check(rec.line_count == 0,
          "chunks: a split UTF-8 sequence emits no partial line");
    char frag2[32];
    snprintf(frag2, sizeof frag2, "\x98\x83 line\nsec");
    char *c2 = chunk_frame("t1", frag2);
    remote_core_handle_frame(&core, c2, core.generation, &s, 0);
    free(c2);
    check(rec.line_count == 1 &&
              strstr(rec.lines, "first \xe2\x98\x83 line\n") != NULL,
          "chunks: the completed line arrives whole, UTF-8 intact");
    char *c3 = chunk_frame("t1", "ond line");
    remote_core_handle_frame(&core, c3, core.generation, &s, 0);
    free(c3);
    check(rec.line_count == 1,
          "chunks: a trailing partial line is held");
    char *df = done_frame("ok", 0, "none",
                          "first \xe2\x98\x83 line\nsecond line",
                          NULL, 0);
    remote_core_handle_frame(&core, df, core.generation, &s, 0);
    free(df);
    check(rec.line_count == 2 &&
              strstr(rec.lines, "second line\n") != NULL,
          "chunks: the held partial line flushes at the turn's end");
    check(rec.done_count == 1 &&
              strcmp(rec.last_done_text,
                     "first \xe2\x98\x83 line\nsecond line") == 0,
          "chunks: done carries the frame's full text as the record");
    check(strcmp(rec.events, "LLD") == 0,
          "chunks: event order is line, line, done");
    remote_core_destroy(&core);
}

static void test_generation_drop(void) {
    RemoteCore core;
    remote_core_init(&core);
    core.configured = 1;
    rec_reset();
    RemoteSink s = test_sink();
    char *frame = NULL;
    remote_core_begin_turn(&core, "t1", "s1", "hi", NULL, &frame);
    free(frame);
    unsigned stale = core.generation;
    remote_core_bump_generation(&core);
    /* The turn restarts under the new generation. */
    remote_core_begin_turn(&core, "t2", "s1", "again", NULL, &frame);
    free(frame);
    char *df = done_frame("ok", 0, "none", "stale reply", NULL, 0);
    int consumed = remote_core_handle_frame(&core, df, stale, &s, 0);
    free(df);
    check(consumed == 0 && rec.done_count == 0,
          "generation: a stale generation's done is dropped");
    df = done_frame("ok", 0, "none", "fresh reply", NULL, 0);
    consumed = remote_core_handle_frame(&core, df, core.generation,
                                        &s, 0);
    free(df);
    check(consumed == 1 && rec.done_count == 1 &&
              strcmp(rec.last_done_text, "fresh reply") == 0,
          "generation: the current generation's done lands");
    remote_core_destroy(&core);
}

static void test_legb_drop_and_chatd_death(void) {
    RemoteCore core;
    remote_core_init(&core);
    core.configured = 1;
    remote_core_set_target(&core, "bench");
    rec_reset();
    RemoteSink s = test_sink();
    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/status\",\"bridge\":"
                "\"connected\",\"endpoint_id\":\"bench\","
                "\"driver_configured\":true,\"tools_leg\":\"up\"}",
                0);
    char *frame = NULL;
    remote_core_begin_turn(&core, "t1", "s1", "hi", NULL, &frame);
    free(frame);
    char *c1 = chunk_frame("t1", "partial ans");
    remote_core_handle_frame(&core, c1, core.generation, &s, 0);
    free(c1);
    feed_status(&core,
                "{\"v\":1,\"type\":\"chat/status\",\"bridge\":"
                "\"gone\",\"endpoint_id\":\"\",\"driver_configured\":"
                "false,\"tools_leg\":\"down\"}",
                10);
    check(rec.done_count == 1 && rec.last_done.spawn_failed == 0 &&
              strstr(rec.last_done.error,
                     "connection to the bench endpoint lost") != NULL &&
              strcmp(rec.last_done_text, "partial ans") == 0,
          "Leg B drop mid-turn: app's own error note, partial kept");

    /* chatd death during a turn, then a second death. */
    rec_reset();
    remote_core_begin_turn(&core, "t2", "s1", "hi", NULL, &frame);
    free(frame);
    remote_core_chatd_exited(&core, 7, &s, core.generation);
    check(rec.done_count == 1 && rec.last_done.spawn_failed == 1 &&
              strstr(rec.last_done.error,
                     "the chat rendezvous exited") != NULL,
          "chatd death mid-turn: DONE with spawn_failed semantics");
    remote_core_chatd_exited(&core, 7, &s, core.generation);
    check(rec.gone_count == 1 && rec.last_gone_code == 7,
          "chatd death between turns: GONE with its exit code");
    check(remote_core_status(&core, 0) ==
              REMOTE_STATUS_RENDEZVOUS_DOWN &&
              remote_core_check_send(&core, 0) == REMOTE_UNREACHABLE,
          "second chatd death: RENDEZVOUS_DOWN, sends refuse");
    remote_core_destroy(&core);
}

/* Coordinator-added check: a tool result's image (section 3.6)
 * is decoded and saved into the core's image inbox, and the
 * sink's image callback receives the name and temp path. */
static char img_name[128];
static char img_path[1024];
static int img_calls;
static void sink_image(void *ctx, RemoteImage *image, unsigned gen) {
    (void)ctx;
    (void)gen;
    img_calls++;
    snprintf(img_name, sizeof img_name, "%s", image->name);
    snprintf(img_path, sizeof img_path, "%s", image->temp_path);
    free(image->name);
    free(image->temp_path);
    free(image);
}

static void test_tool_image_save(void) {
    RemoteCore core;
    remote_core_init(&core);
    remote_core_set_target(&core, "bench");
    core.configured = 1;
    char dir[] = "/tmp/test-remote-img-XXXXXX";
    check(mkdtemp(dir) != NULL, "image: temp inbox created");
    remote_core_set_image_inbox(&core, dir);
    RemoteSink s = test_sink();
    s.image = sink_image;
    img_calls = 0;
    img_name[0] = img_path[0] = '\0';
    remote_core_handle_frame(
        &core,
        "{\"v\":1,\"type\":\"chat/tool_result\",\"turn_id\":\"t1\","
        "\"call_id\":\"t1\",\"tool\":\"capture_screen\","
        "\"is_error\":false,\"summary\":\"capture_screen\","
        "\"image\":{\"name\":\"capture_screen.png\","
        "\"mime\":\"image/png\",\"data\":\"aGVsbG8=\"}}",
        core.generation, &s, 0);
    check(img_calls == 1, "image: sink image callback fired once");
    check(strcmp(img_name, "capture_screen.png") == 0,
          "image: the frame's name is carried");
    FILE *f = fopen(img_path, "rb");
    char bytes[16] = {0};
    size_t got = f ? fread(bytes, 1, sizeof bytes - 1, f) : 0;
    if (f) fclose(f);
    check(got == 5 && strcmp(bytes, "hello") == 0,
          "image: saved bytes are the decoded payload");
    if (img_path[0]) unlink(img_path);
    rmdir(dir);
    remote_core_destroy(&core);
}

static int run_unit(void) {
    test_done_mapping();
    test_status_transitions();
    test_chunk_splitting();
    test_generation_drop();
    test_legb_drop_and_chatd_death();
    test_tool_image_save();
    printf("---\n%s: %d checks, %d failure(s)\n",
           failures ? "TEST_REMOTE FAILED" : "TEST_REMOTE PASSED",
           checks, failures);
    return failures ? 1 : 0;
}

/* ---------- loopback harness ---------- */
#ifdef __unix__
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define LOOPBACK_PORT 18739
#define LOOPBACK_TOKEN "loopback-chat-token"

typedef struct {
    int fd;
    char buf[65536];
    size_t pos, len;
} LineReader;

/* One line (heap, no terminator) or NULL on timeout/EOF. */
static char *lr_line(LineReader *lr, int timeout_ms) {
    size_t cap = 4096, len = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    for (;;) {
        while (lr->pos < lr->len) {
            char c = lr->buf[lr->pos++];
            if (c == '\n') {
                if (len && out[len - 1] == '\r') len--;
                out[len] = '\0';
                return out;
            }
            if (len + 2 > cap) {
                cap *= 2;
                char *next = (char *)realloc(out, cap);
                if (!next) {
                    free(out);
                    return NULL;
                }
                out = next;
            }
            out[len++] = c;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(lr->fd, &rfds);
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int ready = select(lr->fd + 1, &rfds, NULL, NULL, &tv);
        if (ready <= 0) {
            free(out);
            return NULL;
        }
        ssize_t n = read(lr->fd, lr->buf, sizeof lr->buf);
        if (n <= 0) {
            free(out);
            return NULL;
        }
        lr->pos = 0;
        lr->len = (size_t)n;
    }
}

typedef struct {
    pid_t chatd_pid;
    int chatd_in;  /* harness -> chatd stdin */
    LineReader lr; /* chatd stdout */
    pid_t double_pid;
    RemoteCore core;
    RemoteSink sink;
} Harness;

static void harness_write(Harness *h, const char *frame) {
    size_t n = strlen(frame);
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = write(h->chatd_in, frame + sent, n - sent);
        if (w <= 0) break;
        sent += (size_t)w;
    }
    ssize_t w = write(h->chatd_in, "\n", 1);
    (void)w;
}

/* Feed chatd frames into the core until pred is satisfied or the
 * patience (ms) runs out. Returns 1 when pred was satisfied. */
typedef int (*Pred)(Harness *h);
static int pump_until(Harness *h, Pred pred, int patience_ms) {
    int waited = 0;
    while (waited <= patience_ms) {
        if (pred && pred(h)) return 1;
        char *line = lr_line(&h->lr, 200);
        waited += 200;
        if (!line) continue;
        if (getenv("REMOTE_HARNESS_DEBUG"))
            fprintf(stderr, "FRAME>> %.160s\n", line);
        remote_core_handle_frame(&h->core, line, h->core.generation,
                                 &h->sink, 5000);
        free(line);
    }
    return pred ? pred(h) : 0;
}

static int pred_connected(Harness *h) {
    return strcmp(h->core.info.bridge, "connected") == 0;
}
static int pred_ready(Harness *h) {
    return remote_core_status(&h->core, 5000) ==
           REMOTE_STATUS_READY;
}
static int pred_driver_empty(Harness *h) {
    return remote_core_status(&h->core, 5000) ==
           REMOTE_STATUS_DRIVER_EMPTY;
}
static int pred_auth_refused(Harness *h) {
    return strcmp(h->core.info.bridge, "auth_refused") == 0;
}
static int pred_done(Harness *h) {
    (void)h;
    return rec.done_count >= 1;
}

static int harness_start_chatd(Harness *h, const char *dir) {
    const char *chatd_bin = getenv("CHATD_BIN");
    if (!chatd_bin || !*chatd_bin) chatd_bin = "./build/tether-chatd";
    int in_pipe[2], out_pipe[2];
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) return 0;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        setenv("MUSE_TETHER_HOME", dir, 1);
        setenv("MUSE_TETHER_CHATD_ADDR", "127.0.0.1", 1);
        execl(chatd_bin, chatd_bin, (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    h->chatd_pid = pid;
    h->chatd_in = in_pipe[1];
    memset(&h->lr, 0, sizeof h->lr);
    h->lr.fd = out_pipe[0];
    /* Leg A opening: config (the throwaway token rides it, the
     * way Settings rotation would deliver one), then hello. */
    char *cfg = remote_core_build_config_frame(LOOPBACK_PORT, NULL);
    /* remote_core_build_config_frame carries no token by design;
     * the harness pre-writes chat-token.txt instead (see
     * run_loopback), so cfg is sent as built. */
    harness_write(h, cfg);
    free(cfg);
    char *hello = remote_core_build_hello_frame();
    harness_write(h, hello);
    free(hello);
    return 1;
}

static pid_t harness_start_double(const char *scenario) {
    const char *bin = getenv("BRIDGE_DOUBLE_BIN");
    if (!bin || !*bin) bin = "./build/bridge_double";
    pid_t pid = fork();
    if (pid == 0) {
        if (strcmp(scenario, "auth") == 0)
            setenv("BRIDGE_DOUBLE_TOKEN", "the-wrong-token", 1);
        else
            setenv("BRIDGE_DOUBLE_TOKEN", LOOPBACK_TOKEN, 1);
        if (strcmp(scenario, "empty") == 0)
            setenv("BRIDGE_DOUBLE_DRIVER", "0", 1);
        if (strcmp(scenario, "normal") == 0)
            setenv("BRIDGE_DOUBLE_TOOL", "1", 1);
        if (strcmp(scenario, "stop") == 0)
            setenv("BRIDGE_DOUBLE_SLOW_MS", "8000", 1);
        char port[16];
        snprintf(port, sizeof port, "%d", LOOPBACK_PORT);
        execl(bin, bin, "127.0.0.1", port, (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void harness_stop(Harness *h) {
    if (h->double_pid > 0) {
        kill(h->double_pid, SIGTERM);
        int status = 0;
        waitpid(h->double_pid, &status, 0);
        h->double_pid = 0;
    }
    if (h->chatd_in > 0) close(h->chatd_in);
    if (h->chatd_pid > 0) {
        int status = 0;
        waitpid(h->chatd_pid, &status, 0);
    }
}

static void harness_begin(Harness *h, const char *text) {
    char *frame = NULL;
    int rc = remote_core_begin_turn(&h->core, "loop-0001",
                                    "loopback-session", text, NULL,
                                    &frame);
    check(rc == AGENT_OK && frame != NULL, "loopback: turn begins");
    if (frame) {
        if (getenv("REMOTE_HARNESS_DEBUG"))
            fprintf(stderr, "WRITE>> %.160s\n", frame);
        harness_write(h, frame);
        free(frame);
    }
}

static int run_loopback(const char *scenario) {
    if (strcmp(scenario, "notconfigured") == 0) {
        RemoteCore core;
        remote_core_init(&core);
        check(remote_core_check_send(&core, 0) ==
                  AGENT_NOT_CONFIGURED,
              "loopback notconfigured: gate returns NOT_CONFIGURED");
        RemoteStatusInfo info;
        remote_core_status_info(&core, 0, &info);
        char text[512];
        remote_status_text(info.status, &info, text, sizeof text);
        check(strstr(text, "no endpoint is configured") != NULL,
              "loopback notconfigured: status text names the remedy");
        remote_core_destroy(&core);
        printf("---\n%s: %d checks, %d failure(s)\n",
               failures ? "LOOPBACK FAILED" : "LOOPBACK PASSED",
               checks, failures);
        return failures ? 1 : 0;
    }

    char tmpl[] = "/tmp/mt-remote-loop-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) {
        printf("FAIL: mkdtemp\n");
        return 1;
    }
    /* The token reaches chatd through its file, exactly as in
     * production; the harness never puts it in a frame. */
    {
        char path[1200];
        snprintf(path, sizeof path, "%s/chat-token.txt", dir);
        FILE *f = fopen(path, "w");
        if (f) {
            fputs(LOOPBACK_TOKEN "\n", f);
            fclose(f);
        }
    }
    Harness h;
    memset(&h, 0, sizeof h);
    h.chatd_in = -1;
    remote_core_init(&h.core);
    h.core.configured = 1;
    remote_core_set_target(&h.core, "bench");
    remote_core_note_transport_start(&h.core, 0);
    h.sink = test_sink();
    rec_reset();
    check(harness_start_chatd(&h, dir) == 1, "loopback: chatd spawns");

    if (strcmp(scenario, "unreachable") == 0) {
        pump_until(&h, NULL, 600);
        check(remote_core_status(&h.core, 20000) ==
                  REMOTE_STATUS_UNREACHABLE,
              "loopback unreachable: status past grace");
        check(remote_core_check_send(&h.core, 20000) ==
                  REMOTE_UNREACHABLE,
              "loopback unreachable: gate returns REMOTE_UNREACHABLE");
        harness_stop(&h);
        remote_core_destroy(&h.core);
        printf("---\n%s: %d checks, %d failure(s)\n",
               failures ? "LOOPBACK FAILED" : "LOOPBACK PASSED",
               checks, failures);
        return failures ? 1 : 0;
    }

    h.double_pid = harness_start_double(scenario);

    if (strcmp(scenario, "auth") == 0) {
        check(pump_until(&h, pred_auth_refused, 8000) == 1,
              "loopback auth: chatd reports the refusal");
        check(remote_core_status(&h.core, 5000) ==
                  REMOTE_STATUS_AUTH_REFUSED,
              "loopback auth: status reads AUTH_REFUSED");
        check(remote_core_check_send(&h.core, 5000) ==
                  REMOTE_AUTH_REFUSED,
              "loopback auth: gate returns REMOTE_AUTH_REFUSED");
        int status = 0;
        waitpid(h.double_pid, &status, 0);
        h.double_pid = 0;
        check(WIFEXITED(status) && WEXITSTATUS(status) == 2,
              "loopback auth: the double exits 2 on refusal");
        harness_stop(&h);
        remote_core_destroy(&h.core);
        printf("---\n%s: %d checks, %d failure(s)\n",
               failures ? "LOOPBACK FAILED" : "LOOPBACK PASSED",
               checks, failures);
        return failures ? 1 : 0;
    }

    if (strcmp(scenario, "normal") == 0) {
        check(pump_until(&h, pred_ready, 8000) == 1,
              "loopback: the double connects and chatd reports it");
    } else if (strcmp(scenario, "empty") == 0) {
        check(pump_until(&h, pred_driver_empty, 8000) == 1,
              "loopback: the double connects and chatd reports it");
    } else {
        check(pump_until(&h, pred_connected, 8000) == 1,
              "loopback: the double connects and chatd reports it");
    }

    if (strcmp(scenario, "normal") == 0) {
        check(remote_core_status(&h.core, 5000) ==
                  REMOTE_STATUS_READY,
              "loopback normal: status READY before the turn");
        harness_begin(&h, "hello endpoint");
        check(pump_until(&h, pred_done, 10000) == 1,
              "loopback normal: the turn completes");
        check(rec.last_done.exit_code == 0 &&
                  rec.last_done.spawn_failed == 0 &&
                  rec.last_done.images_delivered ==
                      AGENT_IMAGES_STDIN,
              "loopback normal: done ok, images stdin");
        check(strstr(rec.last_done_text,
                     "bridge_double test reply") != NULL &&
                  strstr(rec.last_done_text, "snowman") != NULL,
              "loopback normal: done text is the double's full reply");
        check(strstr(rec.events, "AAA") != NULL &&
                  strstr(rec.lines, "tool: machine_status") != NULL &&
                  strstr(rec.lines,
                         "tool result: machine_status ok") != NULL,
              "loopback normal: tool_call/tool_result activity lines");
        const char *first_line = strstr(rec.lines, "tool:");
        const char *reply_line = strstr(rec.lines,
                                        "bridge_double test reply");
        check(first_line && reply_line && first_line < reply_line &&
                  rec.events[strlen(rec.events) - 1] == 'D',
              "loopback normal: order is tool activity, reply, done");
        check(rec.payloads_freed ==
                  rec.line_count + rec.activity_count + rec.done_count,
              "loopback normal: every heap payload freed exactly once");
    } else if (strcmp(scenario, "empty") == 0) {
        check(remote_core_status(&h.core, 5000) ==
                  REMOTE_STATUS_DRIVER_EMPTY,
              "loopback empty: status DRIVER_EMPTY");
        check(remote_core_check_send(&h.core, 5000) == AGENT_OK,
              "loopback empty: the gate still lets the send proceed");
        harness_begin(&h, "anyone there");
        check(pump_until(&h, pred_done, 10000) == 1,
              "loopback empty: the turn completes");
        check(rec.last_done.spawn_failed == 1 &&
                  strstr(rec.last_done.error,
                         "no agent driver is configured") != NULL,
              "loopback empty: done is the empty-seat error");
    } else if (strcmp(scenario, "stop") == 0) {
        harness_begin(&h, "slow turn");
        /* Feed frames for about a second of wall time: the
         * double streams its partial chunk and then waits out
         * its slow window, so the stop below lands mid-turn.
         * The partial chunk is a held partial line in the core
         * (no newline yet), so the accumulator is the evidence. */
        for (int i = 0; i < 6; i++) {
            char *line = lr_line(&h.lr, 200);
            if (line) {
                remote_core_handle_frame(&h.core, line,
                                         h.core.generation, &h.sink,
                                         5000);
                free(line);
            }
        }
        check(h.core.splitter.buf &&
                  strstr(h.core.splitter.buf, "partial") != NULL,
              "loopback stop: the partial chunk streamed");
        char *stop = remote_core_build_stop_frame(&h.core);
        check(stop != NULL, "loopback stop: stop frame builds");
        if (stop) {
            harness_write(&h, stop);
            free(stop);
        }
        check(pump_until(&h, pred_done, 10000) == 1,
              "loopback stop: the turn completes");
        check(rec.last_done.stopped == 1 &&
                  strcmp(rec.last_done_text, "partial ") == 0,
              "loopback stop: done stopped with the partial text");
    } else {
        printf("FAIL: unknown loopback scenario '%s'\n", scenario);
        failures++;
    }

    harness_stop(&h);
    remote_core_destroy(&h.core);
    printf("---\n%s: %d checks, %d failure(s)\n",
           failures ? "LOOPBACK FAILED" : "LOOPBACK PASSED",
           checks, failures);
    return failures ? 1 : 0;
}
#endif /* __unix__ */

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 3 && strcmp(argv[1], "loopback") == 0) {
#ifdef __unix__
        return run_loopback(argv[2]);
#else
        printf("FAIL: loopback mode needs a POSIX bench\n");
        return 1;
#endif
    }
    return run_unit();
}
