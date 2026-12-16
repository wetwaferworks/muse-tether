/* test_pairing.c - native bench tests for app/pairing.c
 * (pairing-ease, the short-code pairing card model).
 *
 * Covers the app side of the flow: the pairing-request.txt
 * record the server writes parses strictly (a peer, an
 * exactly-six-digit code, a numeric expiry), the card text
 * carries the address and the code with the compare
 * instruction, approve and deny write the decision file
 * naming the displayed code, the app.journal records the
 * fact of each decision and never the code, and an expired
 * request is not current.
 *
 * The data directory is redirected with MUSE_TETHER_HOME
 * (the server core's own override) to a fresh temp directory.
 *
 * Build and run:
 *   gcc -std=c17 -Wall -Wextra -O2 -o build/test_pairing \
 *       tests/test_pairing.c app/pairing.c server/core.c \
 *       server/json.c server/sha256.c && ./build/test_pairing
 */
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../app/pairing.h"
#include "../server/core.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, name) do { \
    g_checks++; \
    if (cond) { printf("PASS: %s\n", name); } \
    else { printf("FAIL: %s (line %d)\n", name, __LINE__); g_failures++; } \
} while (0)

static char g_dir[512];

static void path_of(char *out, size_t out_len, const char *name) {
    snprintf(out, out_len, "%s/%s", g_dir, name);
}

static void write_text(const char *name, const char *text) {
    char p[640];
    path_of(p, sizeof p, name);
    FILE *f = fopen(p, "wb");
    if (!f) { perror("write_text"); exit(2); }
    fputs(text, f);
    fclose(f);
}

static char *read_text(const char *name) {
    char p[640];
    path_of(p, sizeof p, name);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    static char buf[65536];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static void remove_file(const char *name) {
    char p[640];
    path_of(p, sizeof p, name);
    remove(p);
}

/* A request record in the server's format. */
static void write_request(const char *peer, const char *client,
                          const char *code,
                          const char *requested,
                          long long expires) {
    char text[1024];
    if (client && client[0])
        snprintf(text, sizeof text,
                 "peer=%s\nclient=%s\nrequested=%s\nexpires=%lld\n"
                 "code=%s\n",
                 peer, client, requested, expires, code);
    else
        snprintf(text, sizeof text,
                 "peer=%s\nrequested=%s\nexpires=%lld\ncode=%s\n",
                 peer, requested, expires, code);
    write_text("pairing-request.txt", text);
}

static void test_parse(void) {
    MtPairRequest r;
    long long future = (long long)time(NULL) + 300;
    char text[1024];
    snprintf(text, sizeof text,
             "peer=100.64.0.9\nclient=bench driver\n"
             "requested=2026-12-16T06:00:00Z\nexpires=%lld\n"
             "code=424242\n", future);
    CHECK(pairing_parse_request(text, &r) == 1,
          "a complete record parses");
    CHECK(strcmp(r.peer, "100.64.0.9") == 0, "the peer is read");
    CHECK(strcmp(r.client, "bench driver") == 0,
          "the client label is read");
    CHECK(strcmp(r.code, "424242") == 0, "the code is read");
    CHECK(r.expires_epoch == future, "the expiry is read");
    CHECK(r.key[0] != '\0', "the poll key is built");

    CHECK(pairing_parse_request(
              "client=x\nrequested=t\nexpires=9999999999\n"
              "code=424242\n", &r) == 0,
          "a record without a peer is refused");
    CHECK(pairing_parse_request(
              "peer=100.64.0.9\nrequested=t\nexpires=9999999999\n"
              "code=42424\n", &r) == 0,
          "a five-digit code is refused");
    CHECK(pairing_parse_request(
              "peer=100.64.0.9\nrequested=t\nexpires=9999999999\n"
              "code=42x242\n", &r) == 0,
          "a non-digit code is refused");
    CHECK(pairing_parse_request(
              "peer=100.64.0.9\nrequested=t\ncode=424242\n",
              &r) == 0,
          "a record without an expiry is refused");
    CHECK(pairing_parse_request(
              "peer=100.64.0.9\nrequested=t\nexpires=0\n"
              "code=424242\n", &r) == 0,
          "a zero expiry is refused");
    CHECK(pairing_parse_request(NULL, &r) == 0,
          "NULL text is refused");
}

static void test_card_text(void) {
    MtPairRequest r;
    long long future = (long long)time(NULL) + 300;
    char text[1024];
    snprintf(text, sizeof text,
             "peer=100.64.0.9\nclient=bench driver\n"
             "requested=2026-12-16T06:00:00Z\nexpires=%lld\n"
             "code=424242\n", future);
    pairing_parse_request(text, &r);
    char card[MT_PAIR_CARD_BUF];
    pairing_format_card(&r, card, sizeof card);
    CHECK(strstr(card, "100.64.0.9") != NULL,
          "the card names the client's address");
    CHECK(strstr(card, "424242") != NULL,
          "the card shows the code");
    CHECK(strstr(card, "bench driver") != NULL,
          "the card shows the client label when one was given");
    CHECK(strstr(card, "Approve only when the two codes match")
              != NULL,
          "the card carries the compare instruction");
    CHECK(strstr(card, "pairing token is not shared") != NULL,
          "the card says the token is not shared");
    CHECK(strstr(card, "\xE2\x80\x94") == NULL,
          "the card text has no em dash");
}

static void test_poll_and_decisions(void) {
    long long future = (long long)time(NULL) + 300;

    remove_file("pairing-request.txt");
    remove_file("pairing-decision.txt");
    remove_file("app.journal");
    CHECK(pairing_poll() == 0, "no request file: nothing new");
    CHECK(pairing_current() == NULL, "no request: none current");
    CHECK(pairing_approve() == 0,
          "approve with no request writes nothing");
    CHECK(pairing_deny() == 0,
          "deny with no request writes nothing");

    write_request("100.64.0.9", "bench driver", "424242",
                  "2026-12-16T06:00:00Z", future);
    CHECK(pairing_poll() == 1, "a fresh request polls as new");
    const MtPairRequest *cur = pairing_current();
    CHECK(cur != NULL, "the fresh request is current");
    CHECK(cur && strcmp(cur->peer, "100.64.0.9") == 0 &&
              strcmp(cur->code, "424242") == 0,
          "the current request is the one on disk");
    CHECK(pairing_poll() == 0, "the same request is not new twice");

    CHECK(pairing_approve() == 1, "approve writes a decision");
    char *dec = read_text("pairing-decision.txt");
    CHECK(dec && strstr(dec, "decision=approve") != NULL,
          "the decision file says approve");
    CHECK(dec && strstr(dec, "code=424242") != NULL,
          "the decision names the displayed code");
    char *j = read_text("app.journal");
    CHECK(j && strstr(j, "pairing approved") != NULL,
          "the journal records the approval");
    CHECK(j && strstr(j, "424242") == NULL,
          "the journal never holds the code");

    write_request("100.64.0.10", "", "515151",
                  "2026-12-16T06:01:00Z", future);
    CHECK(pairing_poll() == 1, "a second request polls as new");
    CHECK(pairing_deny() == 1, "deny writes a decision");
    dec = read_text("pairing-decision.txt");
    CHECK(dec && strstr(dec, "decision=deny") != NULL,
          "the decision file says deny");
    CHECK(dec && strstr(dec, "code=515151") != NULL,
          "the denial names its code");
    j = read_text("app.journal");
    CHECK(j && strstr(j, "pairing denied") != NULL,
          "the journal records the denial");
    CHECK(j && strstr(j, "515151") == NULL,
          "the journal never holds the denied code either");
}

static void test_expiry_and_garbage(void) {
    long long past = (long long)time(NULL) - 10;
    write_request("100.64.0.11", "", "606060",
                  "2026-12-16T06:02:00Z", past);
    CHECK(pairing_poll() == 0,
          "an expired request does not poll as new");
    CHECK(pairing_current() == NULL,
          "an expired request is not current");
    CHECK(pairing_approve() == 0,
          "an expired request cannot be approved");

    write_text("pairing-request.txt", "not a record at all\n");
    CHECK(pairing_poll() == 0, "a garbage record is ignored");
    CHECK(pairing_current() == NULL,
          "a garbage record is not current");
}

int main(void) {
    char tmpl[] = "/tmp/test_pairing_XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { perror("mkdtemp"); return 2; }
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    setenv("MUSE_TETHER_HOME", g_dir, 1);

    test_parse();
    test_card_text();
    test_poll_and_decisions();
    test_expiry_and_garbage();

    printf("---\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
