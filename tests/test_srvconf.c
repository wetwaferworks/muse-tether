/* test_srvconf.c - native unit test for app/srvconf.c, the
 * in-app setup model: the app's pen for the server-setup
 * keys of tether.conf (pairing_token, listen, listen_port,
 * file_root).
 *
 * The round trips run through the server's REAL loader
 * (tether_config_load from server/core.c, linked here):
 * what the app writes is what the server reads, or the
 * test fails. Fixtures live in a mkdtemp directory;
 * MUSE_TETHER_HOME points the data-directory wrappers and
 * the loader at it.
 *
 * The token-hygiene checks are the point of the module:
 * after a mint and the listen/roots writes, the minted
 * token must appear in tether.conf (the one place it may
 * live) and NOWHERE else in the data directory, the
 * app.journal above all.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../app/srvconf.h"
#include "../server/core.h"

static int g_checks = 0;
static int g_failures = 0;
#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    static char buf[65536];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static void write_all(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

/* Count lines whose content starts with prefix. */
static int count_prefix_lines(const char *text, const char *prefix) {
    size_t pl = strlen(prefix);
    int count = 0;
    const char *p = text;
    while (p && *p) {
        if (strncmp(p, prefix, pl) == 0) count++;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return count;
}

static int is_hex32(const char *s) {
    if (strlen(s) != 32) return 0;
    for (int i = 0; i < 32; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return 0;
    }
    return 1;
}

int main(void) {
    char tmpl[] = "/tmp/tether-srvconf-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { printf("test_srvconf: no temp dir\n"); return 1; }
    setenv("MUSE_TETHER_HOME", dir, 1);

    char conf[1200], journal[1200], root_a[1200], root_b[1200];
    snprintf(conf, sizeof conf, "%s/tether.conf", dir);
    snprintf(journal, sizeof journal, "%s/app.journal", dir);
    snprintf(root_a, sizeof root_a, "%s/rootA", dir);
    snprintf(root_b, sizeof root_b, "%s/rootB", dir);
    mkdir(root_a, 0700);
    mkdir(root_b, 0700);

    MtSrvConf st;
    TetherConfig cfg;

    /* --- read defaults: a missing file, and the read must
     * not create it --- */
    CHECK(srvconf_read_from(conf, &st) == 1);
    CHECK(st.token_set == 0);
    CHECK(st.listen_enabled == 0);
    CHECK(st.listen_port == 8737);
    CHECK(st.file_root_count == 0);
    {
        struct stat sb;
        CHECK(stat(conf, &sb) != 0); /* still missing */
    }

    /* --- read a hand-written conf, server semantics --- */
    write_all(conf,
        "# a comment\n"
        "permission_mode=ask-first\n"
        "unknown_key=whatever\n"
        "pairing_token=hand-placed-token\n"
        "listen=off\n"
        "listen=on\n"               /* last wins, as in core.c */
        "listen_port=9000\n"
        "build.app=build.bat\n"
        "file_root=/somewhere/a\n"
        "file_root=/somewhere/b\n");
    CHECK(srvconf_read_from(conf, &st) == 1);
    CHECK(st.token_set == 1);
    CHECK(st.listen_enabled == 1);
    CHECK(st.listen_port == 9000);
    CHECK(st.file_root_count == 2);
    CHECK(strcmp(st.file_roots[0], "/somewhere/a") == 0);
    CHECK(strcmp(st.file_roots[1], "/somewhere/b") == 0);

    /* --- token write: preservation and replacement --- */
    CHECK(srvconf_write_token_from(conf, "fresh-token-42") == 1);
    {
        char *text = read_all(conf);
        CHECK(text != NULL);
        CHECK(strstr(text, "# a comment\n") != NULL);
        CHECK(strstr(text, "permission_mode=ask-first\n") != NULL);
        CHECK(strstr(text, "unknown_key=whatever\n") != NULL);
        CHECK(strstr(text, "build.app=build.bat\n") != NULL);
        CHECK(strstr(text, "listen_port=9000\n") != NULL);
        CHECK(strstr(text, "hand-placed-token") == NULL);
        CHECK(count_prefix_lines(text, "pairing_token=") == 1);
        CHECK(strstr(text, "pairing_token=fresh-token-42\n") != NULL);
    }

    /* --- token validation: refusals write nothing --- */
    {
        char *before = strdup(read_all(conf));
        CHECK(srvconf_token_valid("") == 0);
        CHECK(srvconf_token_valid("has space") == 0);
        CHECK(srvconf_token_valid("tab\ttoken") == 0);
        CHECK(srvconf_token_valid("  padded-ok  ") == 1);
        CHECK(srvconf_write_token_from(conf, "") == 0);
        CHECK(srvconf_write_token_from(conf, "two words") == 0);
        char longtok[200];
        memset(longtok, 'a', sizeof longtok - 1);
        longtok[sizeof longtok - 1] = '\0';
        CHECK(srvconf_write_token_from(conf, longtok) == 0);
        char *after = read_all(conf);
        CHECK(strcmp(before, after) == 0);
        free(before);
    }

    /* --- duplicate token lines collapse to one --- */
    write_all(conf,
        "pairing_token=first\n"
        "permission_mode=ask-first\n"
        "pairing_token=second\n");
    CHECK(srvconf_write_token_from(conf, "only-token") == 1);
    {
        char *text = read_all(conf);
        CHECK(count_prefix_lines(text, "pairing_token=") == 1);
        CHECK(strstr(text, "pairing_token=only-token\n") != NULL);
        CHECK(strstr(text, "permission_mode=ask-first\n") != NULL);
    }

    /* --- listen write: in place, duplicates dropped,
     * invalid ports refused --- */
    write_all(conf,
        "# hdr\n"
        "listen=off\n"
        "listen=on\n"
        "permission_mode=ask-first\n");
    CHECK(srvconf_write_listen_from(conf, 0, 0) == 0);
    CHECK(srvconf_write_listen_from(conf, 1, 65536) == 0);
    CHECK(srvconf_write_listen_from(conf, 1, 8737) == 1);
    {
        char *text = read_all(conf);
        CHECK(count_prefix_lines(text, "listen=") == 1);
        CHECK(strstr(text, "listen=on\n") != NULL);
        CHECK(count_prefix_lines(text, "listen_port=") == 1);
        CHECK(strstr(text, "listen_port=8737\n") != NULL);
        CHECK(strstr(text, "# hdr\n") != NULL);
        CHECK(strstr(text, "permission_mode=ask-first\n") != NULL);
    }
    CHECK(srvconf_read_from(conf, &st) == 1);
    CHECK(st.listen_enabled == 1 && st.listen_port == 8737);

    /* --- roots write: the set is replaced as a set --- */
    write_all(conf,
        "# roots below\n"
        "file_root=/old/one\n"
        "permission_mode=ask-first\n"
        "file_root=/old/two\n");
    {
        const char *roots[2];
        roots[0] = root_a;
        roots[1] = root_b;
        CHECK(srvconf_write_roots_from(conf, roots, 2) == 1);
    }
    {
        char *text = read_all(conf);
        CHECK(count_prefix_lines(text, "file_root=") == 2);
        CHECK(strstr(text, "/old/one") == NULL);
        CHECK(strstr(text, "/old/two") == NULL);
        CHECK(strstr(text, "# roots below\n") != NULL);
        CHECK(strstr(text, "permission_mode=ask-first\n") != NULL);
    }
    /* A root carrying a newline would corrupt the file. */
    {
        const char *bad[1];
        bad[0] = "bad\nroot";
        char *before = strdup(read_all(conf));
        CHECK(srvconf_write_roots_from(conf, bad, 1) == 0);
        CHECK(strcmp(before, read_all(conf)) == 0);
        free(before);
        const char *many[9];
        for (int i = 0; i < 9; i++) many[i] = root_a;
        CHECK(srvconf_write_roots_from(conf, many, 9) == 0);
    }

    /* --- round trip through the server's real loader --- */
    CHECK(srvconf_write_listen_from(conf, 1, 8737) == 1);
    CHECK(srvconf_write_token_from(conf, "round-trip-token") == 1);
    CHECK(tether_config_load(&cfg) == 1);
    CHECK(strcmp(cfg.pairing_token, "round-trip-token") == 0);
    CHECK(cfg.listen_enabled == 1);
    CHECK(cfg.listen_port == 8737);
    CHECK(cfg.file_root_count == 2);
    {
        char canon_a[TETHER_PATH_MAX], canon_b[TETHER_PATH_MAX];
        CHECK(tether_canonicalize(root_a, canon_a, sizeof canon_a) == 1);
        CHECK(tether_canonicalize(root_b, canon_b, sizeof canon_b) == 1);
        CHECK(strcmp(cfg.file_roots[0], canon_a) == 0);
        CHECK(strcmp(cfg.file_roots[1], canon_b) == 0);
    }
    /* An empty root set reads back as no roots (fail closed). */
    CHECK(srvconf_write_roots_from(conf, NULL, 0) == 1);
    CHECK(tether_config_load(&cfg) == 1);
    CHECK(cfg.file_root_count == 0);

    /* --- mint: format, starter creation, regeneration --- */
    {
        char dir2[2048], conf2[2048];
        snprintf(dir2, sizeof dir2, "%s/fresh", dir);
        mkdir(dir2, 0700);
        {
            size_t dl = strlen(dir2);
            memcpy(conf2, dir2, dl);
            memcpy(conf2 + dl, "/tether.conf", 13); /* incl. NUL */
        }
        char hex[64];
        CHECK(srvconf_mint_token_in(dir2, hex, sizeof hex) == 1);
        CHECK(is_hex32(hex));
        char *text = read_all(conf2);
        CHECK(text != NULL);
        /* Created from the server's own starter text... */
        CHECK(strstr(text, "# Muse Tether configuration.") != NULL);
        CHECK(strstr(text, "permission_mode=ask-first\n") != NULL);
        /* ...with the minted token as the one token line. */
        CHECK(count_prefix_lines(text, "pairing_token=") == 1);
        char want[128];
        snprintf(want, sizeof want, "pairing_token=%s\n", hex);
        CHECK(strstr(text, want) != NULL);
        /* Regeneration replaces, never accumulates. */
        char hex2[64];
        CHECK(srvconf_mint_token_in(dir2, hex2, sizeof hex2) == 1);
        CHECK(is_hex32(hex2));
        CHECK(strcmp(hex, hex2) != 0);
        text = read_all(conf2);
        CHECK(count_prefix_lines(text, "pairing_token=") == 1);
        snprintf(want, sizeof want, "pairing_token=%s\n", hex2);
        CHECK(strstr(text, want) != NULL);
    }

    /* --- the wrappers journal facts, never the token --- */
    {
        char hex[64];
        CHECK(srvconf_mint_token(hex, sizeof hex) == 1);
        const char *roots[1];
        roots[0] = root_a;
        CHECK(srvconf_write_roots(roots, 1) == 1);
        CHECK(srvconf_write_listen(1, 8740) == 1);
        /* The loader (MUSE_TETHER_HOME is the fixture) sees
         * the wrapper-written state, token included. */
        CHECK(tether_config_load(&cfg) == 1);
        CHECK(strcmp(cfg.pairing_token, hex) == 0);
        CHECK(cfg.listen_enabled == 1 && cfg.listen_port == 8740);
        CHECK(cfg.file_root_count == 1);
        /* tether.conf is the one place the token may live. */
        char *ctext = read_all(conf);
        CHECK(ctext != NULL && strstr(ctext, hex) != NULL);
        /* app.journal records the facts without the value. */
        char *jtext = read_all(journal);
        CHECK(jtext != NULL);
        CHECK(strstr(jtext, "srvconf") != NULL);
        CHECK(strstr(jtext, "pairing token") != NULL);
        CHECK(strstr(jtext, hex) == NULL);
    }

    printf("test_srvconf: %d checks, %d failures\n",
           g_checks, g_failures);
    return g_failures ? 1 : 0;
}
