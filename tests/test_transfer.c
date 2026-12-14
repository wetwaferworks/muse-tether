/* test_transfer.c - Phase 4 F-06.1 transfer tool tests (bench
 * tooling; not part of the product).
 *
 * Drives tether_transfer_tool_call directly against a temp
 * Tether home (MUSE_TETHER_HOME) with a temp file_root, and
 * checks:
 *   - SHA-256 known vectors and base64 round-trip
 *   - a multi-chunk binary artifact (NUL bytes included) moved
 *     chunk by chunk, out of order, verified end to end, visible
 *     at the destination only whole after transfer_finish
 *   - a corrupted chunk is rejected and nothing is written
 *   - a wrong manifest hash makes transfer_finish FAIL (never a
 *     warning): destination absent, state stays incomplete
 *   - interruption leaves the named incomplete state, and a
 *     later transfer_begin under the same manifest resumes it
 *   - confinement escapes are refused
 *   - ask-first fails closed on every transfer subject, the
 *     subjects are recorded, and grants let the transfer through
 *   - transfer_abort removes only the partial state
 *
 * Usage: build/test_transfer (no arguments) */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../server/core.h"
#include "../server/json.h"
#include "../server/sha256.h"
#include "../server/transfer.h"

static int g_checks = 0, g_failures = 0;
#define CHECK(cond, label) do { \
    g_checks++; \
    if (cond) printf("PASS: %s\n", label); \
    else { printf("FAIL: %s\n", label); g_failures++; } \
} while (0)

static char g_home[512], g_root[512];
static TetherConfig g_cfg;

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (f) { fputs(text, f); fclose(f); }
}

static long file_len(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (long)st.st_size;
}

static int file_exists(const char *path) { return file_len(path) >= 0; }

static unsigned char *read_all(const char *path, long *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = (unsigned char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *len_out = n;
    return buf;
}

/* Call a transfer tool with JSON arguments; returns its rc and
 * leaves the result text in out_text. */
static char g_out[1 << 20];
static char g_summary[512];
static int call_tool(const char *name, const char *args_json) {
    char err[128];
    Json *args = json_parse(args_json, err, sizeof err);
    if (!args) { snprintf(g_out, sizeof g_out, "parse error: %s", err); return 99; }
    StrBuf out;
    sb_init(&out);
    int rc = tether_transfer_tool_call(&g_cfg, "stdio", name, args,
                                       &out, g_summary, sizeof g_summary);
    snprintf(g_out, sizeof g_out, "%s", out.buf ? out.buf : "");
    sb_free(&out);
    json_free(args);
    return rc;
}

static void load_cfg(const char *mode) {
    setenv("MUSE_TETHER_PERMISSION_MODE", mode, 1);
    if (!tether_config_load(&g_cfg)) {
        printf("FAIL: config load\n");
        exit(1);
    }
}

/* Build the JSON args for one chunk of buf. */
static char *chunk_args(const char *dest, const unsigned char *buf,
                        long long size, int chunk_size, long long index,
                        int corrupt) {
    long long off = index * (long long)chunk_size;
    long long len = size - off;
    if (len > chunk_size) len = chunk_size;
    unsigned char *tmp = (unsigned char *)malloc((size_t)len);
    memcpy(tmp, buf + off, (size_t)len);
    char hex[65];
    tether_sha256_hex(tmp, (size_t)len, hex);
    if (corrupt) tmp[0] ^= 0xFF; /* corrupt after hashing: declared hash stays */
    size_t b64len = tether_b64_encoded_len((size_t)len);
    char *b64 = (char *)malloc(b64len + 1);
    tether_b64_encode(tmp, (size_t)len, b64);
    char *args = (char *)malloc(b64len + 4096);
    snprintf(args, b64len + 4096,
             "{\"path\":\"%s\",\"index\":%lld,\"sha256\":\"%s\",\"data\":\"%s\"}",
             dest, index, hex, b64);
    free(tmp);
    free(b64);
    return args;
}

int main(void) {
    /* --- SHA-256 + base64 primitives --- */
    char hex[65];
    tether_sha256_hex("abc", 3, hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb4"
                      "10ff61f20015ad") == 0, "sha256(\"abc\") matches FIPS vector");
    tether_sha256_hex("", 0, hex);
    CHECK(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495"
                      "991b7852b855") == 0, "sha256(\"\") matches FIPS vector");
    {
        unsigned char data[256], back[256];
        for (int i = 0; i < 256; i++) data[i] = (unsigned char)i;
        char *enc = (char *)malloc(tether_b64_encoded_len(256) + 1);
        tether_b64_encode(data, 256, enc);
        long n = tether_b64_decode(enc, back, sizeof back);
        CHECK(n == 256 && memcmp(data, back, 256) == 0, "base64 round-trips all byte values");
        free(enc);
    }
    CHECK(tether_transfer_register() == 5, "register reports 5 tools");
    {
        char err[64];
        Json *tools = json_parse(TETHER_TRANSFER_TOOLS_JSON, err, sizeof err);
        CHECK(tools && tools->count == 5, "tools JSON parses with 5 tools");
        if (tools) json_free(tools);
    }

    /* --- fixture: home, root, a 200,003-byte binary artifact --- */
    char tmpl[] = "/tmp/tether-xfer-XXXXXX";
    if (!mkdtemp(tmpl)) { perror("mkdtemp"); return 1; }
    snprintf(g_home, sizeof g_home, "%s/home", tmpl);
    snprintf(g_root, sizeof g_root, "%s/root", tmpl);
    mkdir(g_home, 0700);
    mkdir(g_root, 0700);
    char conf[1200];
    snprintf(conf, sizeof conf, "%s/tether.conf", g_home);
    char conf_text[1200];
    snprintf(conf_text, sizeof conf_text, "file_root=%s\n", g_root);
    write_text(conf, conf_text);
    setenv("MUSE_TETHER_HOME", g_home, 1);

    const long long SIZE = 200003;
    const int CS = 65536;
    const long long NCH = (SIZE + CS - 1) / CS; /* 4 */
    unsigned char *artifact = (unsigned char *)malloc((size_t)SIZE);
    unsigned int rng = 12345u;
    for (long long i = 0; i < SIZE; i++) {
        rng = rng * 1664525u + 1013904223u;
        artifact[i] = (unsigned char)(rng >> 24);
    }
    artifact[0] = 0; artifact[SIZE / 2] = 0; /* binary, NULs included */
    char art_hex[65];
    tether_sha256_hex(artifact, (size_t)SIZE, art_hex);

    char dest[600], part[700], args[4096];
    snprintf(dest, sizeof dest, "%s/artifact.bin", g_root);
    snprintf(part, sizeof part, "%s.tether-part", dest);

    load_cfg("always-allow");

    /* --- round trip, chunks sent out of order --- */
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"size\":%lld,\"sha256\":\"%s\",\"chunk_size\":%d}",
             dest, SIZE, art_hex, CS);
    CHECK(call_tool("transfer_begin", args) == 0, "begin succeeds");
    CHECK(strstr(g_out, "state: incomplete") != NULL, "begin reports incomplete state");
    CHECK(strstr(g_out, "resumed: no") != NULL, "fresh begin is not a resume");
    CHECK(file_exists(part) && !file_exists(dest),
          "partial sibling exists, destination not yet visible");
    const long long order[4] = {2, 0, 3, 1};
    int chunks_ok = 1;
    for (int i = 0; i < 4; i++) {
        char *ca = chunk_args(dest, artifact, SIZE, CS, order[i], 0);
        if (call_tool("transfer_chunk", ca) != 0) chunks_ok = 0;
        free(ca);
    }
    CHECK(chunks_ok, "all 4 chunks accepted out of order");
    CHECK(!file_exists(dest), "destination still invisible before finish");
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", dest);
    CHECK(call_tool("transfer_status", args) == 0 &&
          strstr(g_out, "received_chunks: 4") != NULL,
          "status reports 4 received chunks");
    CHECK(call_tool("transfer_finish", args) == 0, "finish succeeds");
    CHECK(strstr(g_out, "verified: yes") != NULL, "finish reports verified");
    CHECK(!file_exists(part), "partial sibling gone after finish");
    {
        long n = 0;
        unsigned char *back = read_all(dest, &n);
        CHECK(back && n == SIZE && memcmp(back, artifact, (size_t)SIZE) == 0,
              "destination bytes identical to the artifact");
        free(back);
    }
    CHECK(call_tool("transfer_status", args) == 0 &&
          strstr(g_out, "state: complete") != NULL, "status reports complete");

    /* --- corrupted chunk rejected, then resent clean --- */
    char dest2[600], part2[700];
    snprintf(dest2, sizeof dest2, "%s/second.bin", g_root);
    snprintf(part2, sizeof part2, "%s.tether-part", dest2);
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"size\":%lld,\"sha256\":\"%s\",\"chunk_size\":%d}",
             dest2, SIZE, art_hex, CS);
    CHECK(call_tool("transfer_begin", args) == 0, "second begin succeeds");
    {
        char *ca = chunk_args(dest2, artifact, SIZE, CS, 0, 1);
        CHECK(call_tool("transfer_chunk", ca) != 0, "corrupted chunk is an error");
        free(ca);
    }
    CHECK(strstr(g_out, "Chunk rejected") != NULL, "corruption refusal is plain");
    CHECK(strstr(g_summary, "REJECTED") != NULL, "rejection journaled in summary form");
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", dest2);
    CHECK(call_tool("transfer_status", args) == 0 &&
          strstr(g_out, "received_chunks: 0") != NULL,
          "corrupted chunk wrote nothing (0 received)");
    {
        char *ca = chunk_args(dest2, artifact, SIZE, CS, 0, 0);
        CHECK(call_tool("transfer_chunk", ca) == 0, "clean resend of the chunk accepted");
        free(ca);
    }

    /* --- interruption: named incomplete state, then resume --- */
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", dest2);
    CHECK(call_tool("transfer_status", args) == 0 &&
          strstr(g_out, "state: incomplete") != NULL &&
          strstr(g_out, "received_chunks: 1") != NULL,
          "interrupted transfer is a named incomplete state (1 chunk)");
    CHECK(!file_exists(dest2) && file_exists(part2),
          "interrupted: destination absent, partial present");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"size\":%lld,\"sha256\":\"%s\",\"chunk_size\":%d}",
             dest2, SIZE, art_hex, CS);
    CHECK(call_tool("transfer_begin", args) == 0 &&
          strstr(g_out, "resumed: yes") != NULL &&
          strstr(g_out, "received_chunks: 1") != NULL,
          "begin under the same manifest resumes (1 chunk kept)");
    for (long long i = 1; i < NCH; i++) {
        char *ca = chunk_args(dest2, artifact, SIZE, CS, i, 0);
        call_tool("transfer_chunk", ca);
        free(ca);
    }
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", dest2);
    CHECK(call_tool("transfer_finish", args) == 0, "resumed transfer finishes verified");

    /* --- wrong manifest hash: finish FAILS, never warns --- */
    char dest3[600];
    snprintf(dest3, sizeof dest3, "%s/third.bin", g_root);
    char wrong_hex[65];
    tether_sha256_hex("not the artifact", 16, wrong_hex);
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"size\":%lld,\"sha256\":\"%s\",\"chunk_size\":%d}",
             dest3, SIZE, wrong_hex, CS);
    CHECK(call_tool("transfer_begin", args) == 0, "third begin succeeds");
    for (long long i = 0; i < NCH; i++) {
        char *ca = chunk_args(dest3, artifact, SIZE, CS, i, 0);
        call_tool("transfer_chunk", ca);
        free(ca);
    }
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", dest3);
    CHECK(call_tool("transfer_finish", args) != 0, "finish with wrong manifest hash fails");
    CHECK(strstr(g_out, "FAILED verification") != NULL, "failure is named FAILED verification");
    CHECK(!file_exists(dest3), "failed transfer never creates the destination");
    CHECK(call_tool("transfer_status", args) == 0 &&
          strstr(g_out, "verification failed") != NULL,
          "failed transfer stays a named incomplete state");

    /* --- abort removes only the partial state --- */
    CHECK(call_tool("transfer_abort", args) == 0, "abort succeeds");
    char part3[700];
    snprintf(part3, sizeof part3, "%s.tether-part", dest3);
    CHECK(!file_exists(part3), "abort removed the partial file");
    CHECK(call_tool("transfer_status", args) == 0 &&
          strstr(g_out, "state: none") != NULL, "status after abort is none");

    /* --- confinement --- */
    char esc[700];
    snprintf(esc, sizeof esc, "%s/../escape.bin", g_root);
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"size\":%lld,\"sha256\":\"%s\"}",
             esc, SIZE, art_hex);
    CHECK(call_tool("transfer_begin", args) != 0 &&
          strstr(g_out, "outside the configured file roots") != NULL,
          "../ escape refused by confinement");
    snprintf(args, sizeof args,
             "{\"path\":\"/etc/tether-escape.bin\",\"size\":%lld,\"sha256\":\"%s\"}",
             SIZE, art_hex);
    CHECK(call_tool("transfer_begin", args) != 0 &&
          strstr(g_out, "outside the configured file roots") != NULL,
          "absolute path outside roots refused");

    /* --- ask-first: fail closed on every subject, then grants --- */
    load_cfg("ask-first");
    char dest4[600];
    snprintf(dest4, sizeof dest4, "%s/fourth.bin", g_root);
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"size\":%lld,\"sha256\":\"%s\",\"chunk_size\":%d}",
             dest4, SIZE, art_hex, CS);
    CHECK(call_tool("transfer_begin", args) != 0 &&
          strstr(g_out, "Permission not granted") != NULL,
          "ask-first begin fails closed");
    {
        char *ca = chunk_args(dest4, artifact, SIZE, CS, 0, 0);
        CHECK(call_tool("transfer_chunk", ca) != 0, "ask-first chunk fails closed");
        free(ca);
    }
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", dest4);
    CHECK(call_tool("transfer_finish", args) != 0, "ask-first finish fails closed");
    CHECK(call_tool("transfer_status", args) != 0, "ask-first status fails closed");
    CHECK(call_tool("transfer_abort", args) != 0, "ask-first abort fails closed");
    {
        char req[600];
        snprintf(req, sizeof req, "%s/permission-requests.log", g_home);
        long n = 0;
        unsigned char *log = read_all(req, &n);
        CHECK(log != NULL, "permission-requests.log exists");
        if (log) {
            char canon[700];
            snprintf(canon, sizeof canon, "%s", g_root);
            /* canonical root: on the bench /tmp may symlink; use the
             * subject prefix every line must carry */
            CHECK(strstr((char *)log, "transfer_begin ") != NULL,
                  "subject recorded: transfer_begin");
            CHECK(strstr((char *)log, "transfer_chunk ") != NULL &&
                  strstr((char *)log, "chunk 0") != NULL,
                  "subject recorded: transfer_chunk with index");
            CHECK(strstr((char *)log, "transfer_finish ") != NULL,
                  "subject recorded: transfer_finish");
            CHECK(strstr((char *)log, "transfer_status ") != NULL,
                  "subject recorded: transfer_status");
            CHECK(strstr((char *)log, "transfer_abort ") != NULL,
                  "subject recorded: transfer_abort");
            (void)canon;
            free(log);
        }
    }
    {
        char grants[600];
        snprintf(grants, sizeof grants, "%s/grants.txt", g_home);
        write_text(grants, "transfer_*\n");
    }
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"size\":%lld,\"sha256\":\"%s\",\"chunk_size\":%d}",
             dest4, SIZE, art_hex, CS);
    CHECK(call_tool("transfer_begin", args) == 0,
          "grant 'transfer_*' lets begin through in ask-first");
    {
        char *ca = chunk_args(dest4, artifact, SIZE, CS, 0, 0);
        CHECK(call_tool("transfer_chunk", ca) == 0,
              "grant 'transfer_*' lets a chunk through in ask-first");
        free(ca);
    }

    /* --- unknown names --- */
    CHECK(call_tool("transfer_nope", "{}") == -1, "unknown transfer name returns -1");
    CHECK(call_tool("read_file", "{}") == -1, "non-transfer name returns -1");

    free(artifact);
    printf("---\ntest_transfer: %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
