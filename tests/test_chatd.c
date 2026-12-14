/* test_chatd.c - native unit test for the chat rendezvous
 * (server/chatd.c, docs/CHAT-SPAN.md sections 3.2 to 3.5, 3.7).
 * Bench tooling, not part of the product. Build:
 *   gcc -std=c17 -Wall -Wextra -o build/test_chatd \
 *       tests/test_chatd.c server/chatd.c server/core.c server/json.c -lpthread
 * The core under test is transport-free: frames are driven
 * through capturing sinks, and journal assertions read the
 * journal file in a fresh temp data directory.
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
#include <unistd.h>

#include "../server/chatd.h"

/* ---------- capturing sink ---------- */

typedef struct {
    char buf[65536];
    size_t len;
    int frames;
} Sink;

static void sink_emit(void *ctx, const char *line) {
    Sink *s = (Sink *)ctx;
    size_t n = strlen(line);
    if (s->len + n + 2 <= sizeof s->buf) {
        memcpy(s->buf + s->len, line, n);
        s->len += n;
        s->buf[s->len++] = '\n';
        s->buf[s->len] = '\0';
    }
    s->frames++;
}

static void sink_reset(Sink *s) {
    s->len = 0;
    s->buf[0] = '\0';
    s->frames = 0;
}

static int sink_has(const Sink *s, const char *needle) {
    return strstr(s->buf, needle) != NULL;
}

/* ---------- checks ---------- */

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

static char *read_whole(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0) size = 0;
    char *buf = (char *)malloc((size_t)size + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

#define GOOD_TOKEN "test-chat-token-0123456789"
#define WRONG_TOKEN "wrong-token-value-abcdef"

int main(void) {
    char tmpl[] = "/tmp/mt-chatd-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { printf("FAIL: mkdtemp\n"); return 1; }

    Chatd d;
    Sink app, bridge;
    memset(&app, 0, sizeof app);
    memset(&bridge, 0, sizeof bridge);

    chatd_init(&d, dir);
    d.app_present = 1;

    /* --- no token: no listener --- */
    check(chatd_can_listen(&d) == 0,
          "no listener without a chat token");

    /* --- config: token persistence without journaling the value --- */
    sink_reset(&app); sink_reset(&bridge);
    char config_line[512];
    snprintf(config_line, sizeof config_line,
             "{\"v\":1,\"type\":\"chat/config\",\"chat_port\":18738,"
             "\"chat_token\":\"%s\"}", GOOD_TOKEN);
    check(chatd_handle_app_line(&d, config_line, sink_emit, &app,
                                sink_emit, &bridge) == 0,
          "chat/config is consumed, not relayed");
    check(d.chat_port == 18738, "chat/config sets the port");
    check(d.has_token && chatd_can_listen(&d) == 1,
          "config token makes the listener possible");
    char token_path[1200];
    snprintf(token_path, sizeof token_path, "%s/chat-token.txt", dir);
    char *token_file = read_whole(token_path);
    check(token_file && strstr(token_file, GOOD_TOKEN) != NULL,
          "config token persisted to chat-token.txt");
    free(token_file);
    char *journal_text = read_whole(d.cfg.journal_path);
    check(journal_text && strstr(journal_text, GOOD_TOKEN) == NULL,
          "journal never contains the token value");
    free(journal_text);

    /* token round-trips through the file */
    Chatd d2;
    chatd_init(&d2, dir);
    check(chatd_load_token(&d2) == 1 &&
              strcmp(d2.expected_token, GOOD_TOKEN) == 0,
          "persisted token loads back from chat-token.txt");

    /* --- relay only after Leg B auth --- */
    const char *turn =
        "{\"v\":1,\"type\":\"chat/turn\",\"turn_id\":\"t1\","
        "\"session_id\":\"s1\",\"text\":\"hello\"}";
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_handle_app_line(&d, turn, sink_emit, &app,
                                sink_emit, &bridge) == 0,
          "Leg A turn is not relayed before Leg B auth");
    check(bridge.frames == 0, "bridge receives nothing before auth");
    check(sink_has(&app, "\"code\":\"auth_required\""),
          "pre-auth turn is answered auth_required on Leg A");

    /* --- non-auth first line is dropped --- */
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_authenticate_bridge_line(&d, turn, sink_emit, &app,
                                         sink_emit, &bridge) == 0,
          "non-auth first line is refused");
    check(sink_has(&bridge, "\"type\":\"chat/auth_result\"") &&
              sink_has(&bridge, "\"ok\":false"),
          "refusal carries chat/auth_result ok:false");
    check(strcmp(d.bridge, CHATD_BRIDGE_AUTH_REFUSED) == 0 &&
              sink_has(&app, "\"bridge\":\"auth_refused\""),
          "auth refusal injects chat/status to the app");
    check(d.leg_b_authenticated == 0, "refused bridge is not authed");

    /* --- wrong token: refused, journaled without the value --- */
    char auth_wrong[256];
    snprintf(auth_wrong, sizeof auth_wrong,
             "{\"v\":1,\"type\":\"chat/auth\",\"id\":\"a1\","
             "\"token\":\"%s\"}", WRONG_TOKEN);
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_authenticate_bridge_line(&d, auth_wrong, sink_emit,
                                         &app, sink_emit, &bridge) == 0,
          "wrong token is refused");
    journal_text = read_whole(d.cfg.journal_path);
    check(journal_text && strstr(journal_text, "auth failed") != NULL,
          "auth failure is journaled");
    check(journal_text && strstr(journal_text, WRONG_TOKEN) == NULL &&
              strstr(journal_text, GOOD_TOKEN) == NULL,
          "journal holds neither attempted nor expected token");
    free(journal_text);

    /* --- good auth: result, status, peer --- */
    char auth_good[256];
    snprintf(auth_good, sizeof auth_good,
             "{\"v\":1,\"type\":\"chat/auth\",\"id\":\"a2\","
             "\"token\":\"%s\"}", GOOD_TOKEN);
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_authenticate_bridge_line(&d, auth_good, sink_emit,
                                         &app, sink_emit, &bridge) == 1,
          "correct token authenticates");
    check(sink_has(&bridge, "\"ok\":true") &&
              sink_has(&bridge, "\"id\":\"a2\""),
          "auth_result ok:true echoes the id");
    check(sink_has(&bridge, "\"type\":\"chat/peer\"") &&
              sink_has(&bridge, "\"app\":\"present\""),
          "chat/peer present follows auth while the app is attached");
    check(sink_has(&app, "\"bridge\":\"connected\""),
          "auth injects chat/status connected to the app");

    /* --- relay after auth, both directions, unchanged --- */
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_handle_app_line(&d, turn, sink_emit, &app,
                                sink_emit, &bridge) == 1 &&
              sink_has(&bridge, "\"text\":\"hello\""),
          "Leg A turn relays unchanged after auth");
    const char *chunk =
        "{\"v\":1,\"type\":\"chat/chunk\",\"turn_id\":\"t1\","
        "\"text\":\"hi there\"}";
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_handle_bridge_line(&d, chunk, sink_emit, &app,
                                   sink_emit, &bridge) == 1 &&
              sink_has(&app, "\"text\":\"hi there\""),
          "Leg B chunk relays unchanged to the app");

    /* --- bridge hello updates status; status never relayed --- */
    const char *hello =
        "{\"v\":1,\"type\":\"chat/hello\",\"endpoint_id\":\"bench\","
        "\"driver\":{\"configured\":true,\"mode\":\"session\","
        "\"class\":\"mcp\"},\"tools\":{\"leg\":\"up\",\"count\":9},"
        "\"sessions\":[]}";
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_handle_bridge_line(&d, hello, sink_emit, &app,
                                   sink_emit, &bridge) == 0,
          "bridge hello is consumed, not relayed");
    check(sink_has(&app, "\"type\":\"chat/status\"") &&
              sink_has(&app, "\"endpoint_id\":\"bench\"") &&
              sink_has(&app, "\"driver_configured\":true") &&
              sink_has(&app, "\"tools_leg\":\"up\""),
          "bridge hello injects a full chat/status snapshot");
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_handle_bridge_line(
              &d, "{\"v\":1,\"type\":\"chat/status\",\"bridge\":\"x\"}",
              sink_emit, &app, sink_emit, &bridge) == 0 &&
              app.frames == 0,
          "a bridge chat/status frame is never relayed");

    /* --- app hello requests a snapshot --- */
    sink_reset(&app); sink_reset(&bridge);
    chatd_handle_app_line(&d, "{\"v\":1,\"type\":\"chat/hello\"}",
                          sink_emit, &app, sink_emit, &bridge);
    check(sink_has(&app, "\"type\":\"chat/status\""),
          "app chat/hello is answered with chat/status");

    /* --- ping/pong on both legs --- */
    sink_reset(&app); sink_reset(&bridge);
    chatd_handle_bridge_line(
        &d, "{\"v\":1,\"type\":\"chat/ping\",\"id\":\"p1\"}",
        sink_emit, &app, sink_emit, &bridge);
    check(sink_has(&bridge, "\"type\":\"chat/pong\"") &&
              sink_has(&bridge, "\"id\":\"p1\""),
          "bridge chat/ping is answered chat/pong on Leg B");
    sink_reset(&app); sink_reset(&bridge);
    chatd_handle_app_line(
        &d, "{\"v\":1,\"type\":\"chat/ping\",\"id\":7}",
        sink_emit, &app, sink_emit, &bridge);
    check(sink_has(&app, "\"type\":\"chat/pong\"") &&
              sink_has(&app, "\"id\":7"),
          "app chat/ping is answered chat/pong on Leg A");

    /* --- unknown type answered, not relayed --- */
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_handle_bridge_line(
              &d, "{\"v\":1,\"type\":\"chat/bogus\"}", sink_emit, &app,
              sink_emit, &bridge) == 0 &&
              sink_has(&bridge, "\"code\":\"unknown_type\"") &&
              app.frames == 0,
          "unknown bridge type gets unknown_type and is not relayed");

    /* --- kill switch closes Leg B at the frame boundary --- */
    char stop_path[1200];
    snprintf(stop_path, sizeof stop_path, "%s/tether.stop", dir);
    FILE *sf = fopen(stop_path, "w");
    if (sf) fclose(sf);
    check(chatd_kill_switch_engaged(&d) == 1,
          "kill switch is seen in the data directory");
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_check_kill_switch(&d, sink_emit, &app) == 1,
          "kill switch closes an active Leg B");
    check(d.leg_b_authenticated == 0 &&
              strcmp(d.bridge, CHATD_BRIDGE_GONE) == 0 &&
              sink_has(&app, "\"bridge\":\"gone\""),
          "kill switch close reports bridge: gone");
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_handle_app_line(&d, turn, sink_emit, &app,
                                sink_emit, &bridge) == 0 &&
              bridge.frames == 0,
          "nothing relays after the kill switch closed Leg B");
    unlink(stop_path);
    check(chatd_check_kill_switch(&d, sink_emit, &app) == 0,
          "no kill switch action once tether.stop is removed");

    /* --- drop mid-turn: status gone, and chatd synthesizes
     *     no chat/done (section 3.7) --- */
    sink_reset(&app); sink_reset(&bridge);
    check(chatd_authenticate_bridge_line(&d, auth_good, sink_emit,
                                         &app, sink_emit, &bridge) == 1,
          "re-auth for the drop test");
    sink_reset(&app); sink_reset(&bridge);
    chatd_bridge_disconnected(&d, sink_emit, &app);
    check(sink_has(&app, "\"bridge\":\"gone\"") &&
              sink_has(&app, "bridge: gone"),
          "Leg B drop injects chat/status bridge: gone");
    check(!sink_has(&app, "chat/done"),
          "chatd synthesizes no chat/done on a drop");

    printf("---\n%s: %d checks, %d failure(s)\n",
           failures ? "TEST_CHATD FAILED" : "TEST_CHATD PASSED",
           checks, failures);
    return failures ? 1 : 0;
}
