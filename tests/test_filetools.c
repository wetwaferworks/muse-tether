/* test_filetools.c - Operator's Toolkit (Scout) file-sense
 * tool tests (bench tooling; not part of the product).
 *
 * Drives tether_file_tool_call directly against a temp Tether
 * home with a temp file_root, and checks:
 *   - the glob and substring helpers against known cases
 *   - the fragment surface: register count, tools JSON parses,
 *     unknown names (including anything delete-like) return -1
 *   - file_info / file_hash facts, hash of a >1 MiB file
 *   - tail_file last-N (with and without trailing newline),
 *     from_line mode, empty file, long-line truncation
 *   - find_files globs, case handling
 *   - search_files substring/glob/case, binary and oversize
 *     skips counted, symlinked directories never descended
 *   - copy_file / move_file semantics, overwrite refusal,
 *     directory rules, move-into-own-subtree refusal
 *   - make_dir single, parents, idempotence
 *   - confinement escapes refused (../, absolute outside,
 *     symlink leaf pointing outside)
 *   - ask-first fails closed with subjects recorded, and a
 *     grant lets exactly the granted tool through
 *
 * Usage: build/test_filetools (no arguments) */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <unistd.h>

#include "../server/core.h"
#include "../server/filetools.h"
#include "../server/json.h"
#include "../server/sha256.h"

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

static void write_bytes(const char *path, const unsigned char *data,
                        size_t n) {
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(data, 1, n, f); fclose(f); }
}

static int path_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static char g_out[1 << 20];
static char g_summary[1024];
static int call_tool(const char *name, const char *args_json) {
    char err[128];
    Json *args = json_parse(args_json, err, sizeof err);
    if (!args) {
        snprintf(g_out, sizeof g_out, "parse error: %s", err);
        return 99;
    }
    StrBuf out;
    sb_init(&out);
    int rc = tether_file_tool_call(&g_cfg, "stdio", name, args,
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

static void args1(char *buf, size_t len, const char *path) {
    snprintf(buf, len, "{\"path\":\"%s\"}", path);
}

int main(void) {
    /* --- pure helpers --- */
    CHECK(tether_glob_match("*.c", "main.c", 1, 0) == 1, "glob *.c hits main.c");
    CHECK(tether_glob_match("*.c", "main.h", 1, 0) == 0, "glob *.c misses main.h");
    CHECK(tether_glob_match("a?c", "abc", 1, 0) == 1, "glob ? matches one char");
    CHECK(tether_glob_match("a?c", "ac", 1, 0) == 0, "glob ? needs a char");
    CHECK(tether_glob_match("*", "anything at all", 1, 0) == 1, "glob * matches all");
    CHECK(tether_glob_match("a*b*c", "aXbYc", 1, 0) == 1, "glob two stars backtrack");
    CHECK(tether_glob_match("a*b*c", "acb", 1, 0) == 0, "glob order matters");
    CHECK(tether_glob_match("a*ab", "aabab", 1, 0) == 1,
          "glob full mode: star gives text back so the tail lands on the end");
    CHECK(tether_glob_match("b*ta", "betax", 1, 0) == 0,
          "glob full mode rejects a trailing extra char");
    CHECK(tether_glob_match("b*ta", "beta;", 0, 0) == 1,
          "glob prefix mode accepts a mid-line tail match");
    CHECK(tether_glob_match("foo", "foobar", 0, 0) == 1, "glob prefix mode");
    CHECK(tether_glob_match("foo", "foobar", 1, 0) == 0, "glob full mode anchors");
    CHECK(tether_glob_match("*.C", "main.c", 1, 1) == 1, "glob case-insensitive");
    CHECK(tether_glob_match("*.C", "main.c", 1, 0) == 0, "glob case-sensitive");
    CHECK(tether_text_contains("hello world", "world", 0) == 1, "contains plain");
    CHECK(tether_text_contains("Hello", "hello", 1) == 1, "contains folded");
    CHECK(tether_text_contains("Hello", "hello", 0) == 0, "contains exact case");
    CHECK(tether_text_contains("abc", "", 0) == 0, "empty needle never matches");

    /* --- fragment surface --- */
    CHECK(tether_file_register() == 8, "register reports 8 tools");
    {
        char err[64];
        Json *tools = json_parse(TETHER_FILE_TOOLS_JSON, err, sizeof err);
        CHECK(tools && tools->count == 8, "tools JSON parses with 8 tools");
        if (tools) json_free(tools);
    }
    CHECK(strstr(TETHER_FILE_TOOLS_JSON, "\"name\":\"delete") == NULL &&
          strstr(TETHER_FILE_TOOLS_JSON, "remove_file") == NULL,
          "no delete-like tool exists in the fragment");

    /* --- fixture --- */
    char tmpl[] = "/tmp/tether-scout-XXXXXX";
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

    char notes[600], sub[600], code[600], deep[600], deeper[600];
    char bin[600], big[600], lines[600], empty[600], longline[600];
    char outside[600], secret[600], esc_link[600], esc_dir[600];
    snprintf(notes, sizeof notes, "%s/notes.txt", g_root);
    snprintf(sub, sizeof sub, "%s/sub", g_root);
    snprintf(code, sizeof code, "%s/sub/code.c", g_root);
    snprintf(deep, sizeof deep, "%s/sub/deep", g_root);
    snprintf(deeper, sizeof deeper, "%s/sub/deep/deeper.txt", g_root);
    snprintf(bin, sizeof bin, "%s/bin.dat", g_root);
    snprintf(big, sizeof big, "%s/big.txt", g_root);
    snprintf(lines, sizeof lines, "%s/lines.txt", g_root);
    snprintf(empty, sizeof empty, "%s/empty.txt", g_root);
    snprintf(longline, sizeof longline, "%s/longline.txt", g_root);
    snprintf(outside, sizeof outside, "%s/outside", tmpl);
    snprintf(secret, sizeof secret, "%s/outside/secret.txt", tmpl);
    snprintf(esc_link, sizeof esc_link, "%s/escape_link", g_root);
    snprintf(esc_dir, sizeof esc_dir, "%s/escape_dir", g_root);
    mkdir(sub, 0700);
    mkdir(deep, 0700);
    mkdir(outside, 0700);

    const char *notes_text =
        "alpha line\nbeta gamma\nALPHA again\nlast line no newline";
    write_text(notes, notes_text);
    write_text(code, "int alpha = 1;\nreturn beta;\n");
    write_text(deeper, "gamma deep\n");
    write_text(lines, "one\ntwo\nthree\n");
    write_text(empty, "");
    {
        unsigned char b[] = {'a', 'l', 'p', 'h', 'a', '\0', 'x'};
        write_bytes(bin, b, sizeof b);
    }
    {
        /* 1 MiB + 1 of 'x': over the search scan cap, hashable. */
        FILE *f = fopen(big, "wb");
        if (!f) { perror("big"); return 1; }
        for (long i = 0; i < (1024 * 1024 + 1); i++) fputc('x', f);
        fclose(f);
    }
    {
        FILE *f = fopen(longline, "w");
        if (!f) { perror("longline"); return 1; }
        for (int i = 0; i < 3000; i++) fputc('a', f);
        fputs("\nshort\n", f);
        fclose(f);
    }
    write_text(secret, "zebraunique\n");
    if (symlink(secret, esc_link) != 0) { perror("symlink file"); return 1; }
    if (symlink(outside, esc_dir) != 0) { perror("symlink dir"); return 1; }

    load_cfg("always-allow");

    char args[4096];

    /* --- fragment dispatch: unknown names --- */
    CHECK(call_tool("delete_file", "{}") == -1, "delete_file is not a tool (-1)");
    CHECK(call_tool("remove_file", "{}") == -1, "remove_file is not a tool (-1)");
    CHECK(call_tool("nonsense", "{}") == -1, "unknown name returns -1");

    /* --- file_info --- */
    args1(args, sizeof args, notes);
    CHECK(call_tool("file_info", args) == 0, "file_info on a file succeeds");
    CHECK(strstr(g_out, "type: file") != NULL, "file_info says file");
    CHECK(strstr(g_out, "size: 54") != NULL, "file_info size is 54");
    CHECK(strstr(g_out, "inside_file_root: yes") != NULL,
          "file_info reports inside the root");
    CHECK(strstr(g_out, "modified: ") != NULL, "file_info reports mtime");
    args1(args, sizeof args, sub);
    CHECK(call_tool("file_info", args) == 0 &&
          strstr(g_out, "type: directory") != NULL,
          "file_info on a directory");
    {
        char missing[600];
        snprintf(missing, sizeof missing, "%s/nope.txt", g_root);
        args1(args, sizeof args, missing);
        CHECK(call_tool("file_info", args) != 0, "file_info on a missing path fails");
    }

    /* --- file_hash --- */
    {
        char expect[65];
        tether_sha256_hex(notes_text, strlen(notes_text), expect);
        args1(args, sizeof args, notes);
        CHECK(call_tool("file_hash", args) == 0, "file_hash succeeds");
        CHECK(strstr(g_out, expect) != NULL, "file_hash matches the one-shot hash");
    }
    {
        /* Streamed reference hash of the >1 MiB file. */
        TetherSha256 ctx;
        tether_sha256_init(&ctx);
        FILE *f = fopen(big, "rb");
        unsigned char block[65536];
        size_t n;
        while ((n = fread(block, 1, sizeof block, f)) > 0)
            tether_sha256_update(&ctx, block, n);
        fclose(f);
        unsigned char digest[32];
        tether_sha256_final(&ctx, digest);
        char expect[65];
        tether_hex_encode(digest, 32, expect);
        args1(args, sizeof args, big);
        CHECK(call_tool("file_hash", args) == 0, "file_hash of a >1 MiB file succeeds");
        CHECK(strstr(g_out, expect) != NULL, "big file streamed hash matches");
        CHECK(strstr(g_out, "size: 1048577") != NULL, "big file size reported");
    }
    args1(args, sizeof args, sub);
    CHECK(call_tool("file_hash", args) != 0, "file_hash on a directory fails");

    /* --- tail_file --- */
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"lines\":2}", notes);
    CHECK(call_tool("tail_file", args) == 0, "tail last-2 succeeds");
    CHECK(strstr(g_out, "last 2 of 4 line(s)") != NULL, "tail header counts lines");
    CHECK(strstr(g_out, "ALPHA again") != NULL &&
          strstr(g_out, "last line no newline") != NULL &&
          strstr(g_out, "beta gamma") == NULL,
          "tail shows exactly the last two lines (no trailing newline case)");
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"lines\":2}", lines);
    CHECK(call_tool("tail_file", args) == 0 &&
          strstr(g_out, "last 2 of 3 line(s)") != NULL &&
          strstr(g_out, "two") != NULL && strstr(g_out, "three") != NULL &&
          strstr(g_out, "one") == NULL,
          "tail with trailing newline counts 3 lines");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"from_line\":2,\"lines\":2}", notes);
    CHECK(call_tool("tail_file", args) == 0 &&
          strstr(g_out, "beta gamma") != NULL &&
          strstr(g_out, "ALPHA again") != NULL &&
          strstr(g_out, "[end of file]") == NULL,
          "tail from_line window without EOF marker");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"from_line\":4,\"lines\":5}", notes);
    CHECK(call_tool("tail_file", args) == 0 &&
          strstr(g_out, "last line no newline") != NULL &&
          strstr(g_out, "[end of file]") != NULL,
          "tail from_line past the end marks EOF");
    args1(args, sizeof args, empty);
    CHECK(call_tool("tail_file", args) == 0 &&
          strstr(g_out, "last 0 of 0 line(s)") != NULL,
          "tail of an empty file");
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"lines\":2}", longline);
    CHECK(call_tool("tail_file", args) == 0 &&
          strstr(g_out, "[line truncated at 2048 chars]") != NULL &&
          strstr(g_out, "short") != NULL,
          "tail truncates a 3000-char line at the stated cap");

    /* --- find_files --- */
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"pattern\":\"*.txt\"}",
             g_root);
    CHECK(call_tool("find_files", args) == 0, "find *.txt succeeds");
    CHECK(strstr(g_out, "notes.txt") != NULL &&
          strstr(g_out, "deeper.txt") != NULL &&
          strstr(g_out, "secret.txt") == NULL,
          "find *.txt finds the tree, never the symlinked dir's contents");
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"pattern\":\"code.*\"}",
             g_root);
    CHECK(call_tool("find_files", args) == 0 &&
          strstr(g_out, "matches: 1") != NULL, "find code.* matches one");
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"pattern\":\"*.TXT\"}",
             g_root);
    CHECK(call_tool("find_files", args) == 0 &&
          strstr(g_out, "notes.txt") != NULL,
          "find is case-insensitive by default");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"pattern\":\"*.TXT\",\"case_sensitive\":true}",
             g_root);
    CHECK(call_tool("find_files", args) == 0 &&
          strstr(g_out, "matches: 0") != NULL,
          "find case_sensitive=true matches nothing");

    /* --- search_files --- */
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"query\":\"alpha\"}",
             g_root);
    CHECK(call_tool("search_files", args) == 0, "search alpha succeeds");
    CHECK(strstr(g_out, "notes.txt:1: alpha line") != NULL,
          "search finds line 1 of notes");
    CHECK(strstr(g_out, "notes.txt:3: ALPHA again") != NULL,
          "search is case-insensitive by default");
    CHECK(strstr(g_out, "code.c:1: int alpha = 1;") != NULL,
          "search descends into subdirectories");
    CHECK(strstr(g_out, "1 binary") != NULL, "search counts the binary skip");
    CHECK(strstr(g_out, "1 over the 1 MiB scan cap") != NULL,
          "search counts the oversize skip");
    CHECK(strstr(g_out, "zebraunique") == NULL,
          "search never enters the symlinked directory");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"query\":\"ALPHA\",\"case_sensitive\":true}",
             g_root);
    CHECK(call_tool("search_files", args) == 0 &&
          strstr(g_out, "notes.txt:3: ALPHA again") != NULL &&
          strstr(g_out, "notes.txt:1:") == NULL,
          "search case_sensitive=true finds only exact case");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"query\":\"b*ta\",\"glob\":true}", g_root);
    CHECK(call_tool("search_files", args) == 0 &&
          strstr(g_out, "beta gamma") != NULL &&
          strstr(g_out, "return beta;") != NULL,
          "search glob pattern hits mid-line");
    snprintf(args, sizeof args, "{\"path\":\"%s\",\"query\":\"gamma\"}", sub);
    CHECK(call_tool("search_files", args) == 0 &&
          strstr(g_out, "deeper.txt:1: gamma deep") != NULL &&
          strstr(g_out, "notes.txt") == NULL,
          "search rooted at a subdirectory stays there");
    snprintf(args, sizeof args, "{\"path\":\"%s\"}", g_root);
    CHECK(call_tool("search_files", args) != 0,
          "search without a query fails");

    /* --- copy_file --- */
    char copy1[600], copy2[600];
    snprintf(copy1, sizeof copy1, "%s/copy.txt", g_root);
    snprintf(copy2, sizeof copy2, "%s/sub/copy2.txt", g_root);
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\"}", notes, copy1);
    CHECK(call_tool("copy_file", args) == 0, "copy succeeds");
    {
        char *got = read_all(copy1);
        CHECK(got && strcmp(got, notes_text) == 0, "copy content matches");
        free(got);
    }
    CHECK(path_exists(notes), "copy leaves the source in place");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\"}", code, copy1);
    CHECK(call_tool("copy_file", args) != 0 &&
          strstr(g_out, "already exists") != NULL,
          "copy onto an existing file is refused without overwrite");
    {
        char *got = read_all(copy1);
        CHECK(got && strcmp(got, notes_text) == 0,
              "refused copy left the destination untouched");
        free(got);
    }
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\",\"overwrite\":true}",
             code, copy1);
    CHECK(call_tool("copy_file", args) == 0, "copy with overwrite succeeds");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\"}", sub, copy2);
    CHECK(call_tool("copy_file", args) != 0, "copy of a directory is refused");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\"}", notes, notes);
    CHECK(call_tool("copy_file", args) != 0, "copy onto itself is refused");

    /* --- move_file --- */
    char moved[600];
    snprintf(moved, sizeof moved, "%s/moved.txt", g_root);
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\"}", copy1, moved);
    CHECK(call_tool("move_file", args) == 0, "move succeeds");
    CHECK(!path_exists(copy1) && path_exists(moved),
          "move removes the source and lands the destination");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\"}", code, moved);
    CHECK(call_tool("move_file", args) != 0 && path_exists(code),
          "move onto an existing file is refused without overwrite");
    char deep2[600];
    snprintf(deep2, sizeof deep2, "%s/sub/deep2", g_root);
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s\"}", deep, deep2);
    CHECK(call_tool("move_file", args) == 0 && dir_exists(deep2),
          "move renames a directory");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"destination\":\"%s/inner\"}", sub, sub);
    CHECK(call_tool("move_file", args) != 0,
          "move of a directory into its own subtree is refused");

    /* --- make_dir --- */
    char nd[600], chain[600];
    snprintf(nd, sizeof nd, "%s/newdir", g_root);
    args1(args, sizeof args, nd);
    CHECK(call_tool("make_dir", args) == 0 && dir_exists(nd),
          "make_dir creates one directory");
    CHECK(call_tool("make_dir", args) == 0 &&
          strstr(g_out, "already exists") != NULL,
          "make_dir on an existing directory reports, not fails");
    snprintf(chain, sizeof chain, "%s/a/b/c", g_root);
    args1(args, sizeof args, chain);
    CHECK(call_tool("make_dir", args) != 0 && !dir_exists(chain),
          "make_dir without parents refuses a missing chain");
    snprintf(args, sizeof args,
             "{\"path\":\"%s\",\"parents\":true}", chain);
    CHECK(call_tool("make_dir", args) == 0 && dir_exists(chain),
          "make_dir with parents creates the chain");
    args1(args, sizeof args, notes);
    CHECK(call_tool("make_dir", args) != 0,
          "make_dir over an existing file fails");
    {
        char climb[700];
        snprintf(climb, sizeof climb, "%s/x/../../outside2/y", g_root);
        snprintf(args, sizeof args,
                 "{\"path\":\"%s\",\"parents\":true}", climb);
        CHECK(call_tool("make_dir", args) != 0,
              "make_dir parents refuses a .. in the missing tail");
        char outchain[700];
        snprintf(outchain, sizeof outchain, "%s/outside/newchain", tmpl);
        snprintf(args, sizeof args,
                 "{\"path\":\"%s\",\"parents\":true}", outchain);
        CHECK(call_tool("make_dir", args) != 0 &&
              !dir_exists(outchain),
              "make_dir parents outside the roots is refused");
    }

    /* --- confinement escapes --- */
    args1(args, sizeof args, "/etc/hostname");
    CHECK(call_tool("file_info", args) != 0 &&
          strstr(g_out, "outside the configured file roots") != NULL,
          "absolute path outside the roots is refused");
    {
        char up[700];
        snprintf(up, sizeof up, "%s/../outside", g_root);
        args1(args, sizeof args, up);
        CHECK(call_tool("file_info", args) != 0,
              "a .. escape is refused");
        snprintf(up, sizeof up, "%s/..", g_root);
        snprintf(args, sizeof args, "{\"path\":\"%s\",\"query\":\"zebra\"}",
                 up);
        CHECK(call_tool("search_files", args) != 0,
              "search rooted above the root is refused");
    }
    args1(args, sizeof args, esc_link);
    CHECK(call_tool("tail_file", args) != 0,
          "a symlink leaf pointing outside is refused (canonicalized)");
    args1(args, sizeof args, esc_dir);
    CHECK(call_tool("file_info", args) != 0,
          "a symlinked directory pointing outside is refused");
    {
        char out_dest[700];
        snprintf(out_dest, sizeof out_dest, "%s/outside/stolen.txt", tmpl);
        snprintf(args, sizeof args,
                 "{\"path\":\"%s\",\"destination\":\"%s\"}", notes, out_dest);
        CHECK(call_tool("copy_file", args) != 0 &&
              !path_exists(out_dest),
              "copy to a destination outside the roots is refused");
    }

    /* --- server review regressions (Dec 14) --- */
    {
        /* Phantom lines: a file ending in '\n' has no extra
         * line after it, and an empty file has no lines at all.
         * Glob "*" matches an empty string, so before the fix
         * this search reported one.txt:2 and zero.txt:1: three
         * hits where exactly one exists. */
        char one[600], zero[600], blank2[600];
        snprintf(one, sizeof one, "%s/one.txt", g_root);
        snprintf(zero, sizeof zero, "%s/zero.txt", g_root);
        snprintf(blank2, sizeof blank2, "%s/blank2.txt", g_root);
        write_text(one, "hello\n");
        write_text(zero, "");
        write_text(blank2, "a\n\n");
        snprintf(args, sizeof args,
                 "{\"path\":\"%s\",\"query\":\"*\",\"glob\":true}", g_root);
        CHECK(call_tool("search_files", args) == 0,
              "review: glob * search runs");
        CHECK(strstr(g_out, "one.txt:1: hello") != NULL,
              "review: the real line still hits");
        CHECK(strstr(g_out, "one.txt:2:") == NULL,
              "review: no phantom line after the final newline");
        CHECK(strstr(g_out, "zero.txt") == NULL,
              "review: an empty file has no line 1 to hit");
        CHECK(strstr(g_out, "blank2.txt:2:") != NULL,
              "review: a real empty line (blank line 2) still hits");
    }
    {
        /* A single 64 MiB line: tail must show the line's head
         * (truncated) and the line after it, without buffering
         * the line whole. The child runs the tail; the parent
         * reads the child's peak RSS. Before the fix the peak
         * was larger than the line itself. */
        char huge[600];
        snprintf(huge, sizeof huge, "%s/huge-line.txt", g_root);
        FILE *hf = fopen(huge, "wb");
        CHECK(hf != NULL, "review: huge-line fixture opens");
        if (hf) {
            static char chunk[65536];
            memset(chunk, 'x', sizeof chunk);
            for (int i = 0; i < 1024; i++)
                fwrite(chunk, 1, sizeof chunk, hf);
            fputs("\nsecond-line-marker\n", hf);
            fclose(hf);
            pid_t pid = fork();
            if (pid == 0) {
                snprintf(args, sizeof args,
                         "{\"path\":\"%s\",\"lines\":5}", huge);
                int rc = call_tool("tail_file", args);
                int ok = rc == 0 &&
                         strstr(g_out, "second-line-marker") != NULL &&
                         strstr(g_out, "line truncated") != NULL;
                _exit(ok ? 0 : 1);
            }
            int status = 0;
            waitpid(pid, &status, 0);
            struct rusage ru;
            getrusage(RUSAGE_CHILDREN, &ru);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
                  "review: tail of a 64 MiB line stays correct");
            CHECK(ru.ru_maxrss < 32 * 1024,
                  "review: tail of a 64 MiB line does not buffer it whole");
        }
    }
    {
        /* The no-overwrite refusal must hold at the moment of
         * arrival, not only when the call began: a destination
         * created while a copy is in flight is not clobbered.
         * The parent plants the destination the moment the
         * staging file appears; the window is the whole copy.
         * Before the fix the copy reported success and the
         * planted file was silently replaced. */
        char big_src[600], race_dst[600], stage[700];
        snprintf(big_src, sizeof big_src, "%s/race-src.bin", g_root);
        snprintf(race_dst, sizeof race_dst, "%s/race-dst.bin", g_root);
        snprintf(stage, sizeof stage, "%s.tether-tmp", race_dst);
        FILE *bf = fopen(big_src, "wb");
        CHECK(bf != NULL, "review: race fixture opens");
        if (bf) {
            static unsigned char z[65536];
            for (int i = 0; i < 1024; i++)
                fwrite(z, 1, sizeof z, bf);
            fclose(bf);
            pid_t pid = fork();
            if (pid == 0) {
                snprintf(args, sizeof args,
                         "{\"path\":\"%s\",\"destination\":\"%s\"}",
                         big_src, race_dst);
                int rc = call_tool("copy_file", args);
                _exit(rc == 0 ? 0 : 1);
            }
            struct stat st;
            int planted = 0;
            for (int i = 0; i < 200000 && !planted; i++) {
                if (stat(stage, &st) == 0) {
                    write_text(race_dst, "SENTINEL-DO-NOT-CLOBBER");
                    planted = 1;
                }
            }
            int status = 0;
            waitpid(pid, &status, 0);
            char *landed = read_all(race_dst);
            CHECK(planted, "review: the race fixture planted in time");
            CHECK(landed &&
                  strcmp(landed, "SENTINEL-DO-NOT-CLOBBER") == 0,
                  "review: a destination created mid-copy survives");
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1,
                  "review: the raced copy refuses instead of replacing");
            free(landed);
        }
    }

    /* --- ask-first: fail closed, subjects recorded, grants --- */
    load_cfg("ask-first");
    args1(args, sizeof args, notes);
    CHECK(call_tool("file_info", args) != 0 &&
          strstr(g_out, "Permission not granted") != NULL,
          "ask-first file_info fails closed");
    {
        char req[600];
        snprintf(req, sizeof req, "%s/permission-requests.log", g_home);
        char *log = read_all(req);
        CHECK(log && strstr(log, "file_info ") != NULL,
              "the refused subject was recorded for the owner");
        free(log);
    }
    {
        char blocked[600];
        snprintf(blocked, sizeof blocked, "%s/blocked.txt", g_root);
        snprintf(args, sizeof args,
                 "{\"path\":\"%s\",\"destination\":\"%s\"}", notes, blocked);
        CHECK(call_tool("copy_file", args) != 0 && !path_exists(blocked),
              "ask-first copy fails closed and creates nothing");
    }
    {
        char grants[600];
        snprintf(grants, sizeof grants, "%s/grants.txt", g_home);
        write_text(grants, "file_info *\n");
        load_cfg("ask-first");
        args1(args, sizeof args, notes);
        CHECK(call_tool("file_info", args) == 0,
              "a grant lets file_info through in ask-first");
        char blocked[600];
        snprintf(blocked, sizeof blocked, "%s/blocked.txt", g_root);
        snprintf(args, sizeof args,
                 "{\"path\":\"%s\",\"destination\":\"%s\"}", notes, blocked);
        CHECK(call_tool("copy_file", args) != 0,
              "the file_info grant does not leak to copy_file");
    }

    printf("test_filetools: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
