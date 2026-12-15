/* test_settings.c - native unit test for app/settings.c (Area F).
 *
 * Links app/settings.c + app/config.c + server/core.c with local
 * draw-layer stubs (settings.c's paint paths are exercised only
 * for their return values here; pixel behavior is workstation
 * work). Sets MUSE_TETHER_HOME to a temp dir so the config
 * round-trip runs through a real tether-app.conf.
 *
 * Written by the coordinator at Area F integration: Crew F's own
 * bench test ran from outside the tree (tests/ was not its pen)
 * and was not committed; this file re-covers the same surface
 * from app/settings.h. Its check count is its own.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "../app/settings.h"
#include "../app/config.h"
#include "../server/core.h"

/* ---------- draw-layer stubs ---------- */
struct MtDraw { int unused; };
void mt_draw_fill_round_rect(MtDraw *d, float x, float y, float w,
                             float h, float r, MtColor fill) {
    (void)d; (void)x; (void)y; (void)w; (void)h; (void)r; (void)fill;
}
void mt_draw_stroke_round_rect(MtDraw *d, float x, float y, float w,
                               float h, float r, MtColor color,
                               float stroke_w) {
    (void)d; (void)x; (void)y; (void)w; (void)h; (void)r;
    (void)color; (void)stroke_w;
}
void mt_draw_text(MtDraw *d, const char *utf8, float x, float y,
                  float w, float h, float font_size, MtColor color,
                  int bold) {
    (void)d; (void)utf8; (void)x; (void)y; (void)w; (void)h;
    (void)font_size; (void)color; (void)bold;
}
float mt_measure_text(MtDraw *d, const char *utf8, float w,
                      float font_size, int bold) {
    (void)d; (void)w; (void)bold;
    if (!utf8) return 0.0f;
    return font_size * 1.25f *
           (1.0f + (float)(strlen(utf8) / 48));
}

/* ---------- check harness ---------- */
static int g_checks = 0;
static int g_failures = 0;
#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static char *read_text_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

static int write_text_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t n = strlen(text);
    int ok = fwrite(text, 1, n, f) == n;
    fclose(f);
    return ok;
}

int main(void) {
    char tmpl[] = "/tmp/tether-settings-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { printf("test_settings: no temp dir\n"); return 1; }
    setenv("MUSE_TETHER_HOME", dir, 1);

    char buf[1024];

    /* --- typed accessors round-trip through tether-app.conf --- */
    CHECK(mt_settings_set_repo_dir("/tmp/some-repo") == 1);
    CHECK(mt_settings_get_repo_dir(buf, sizeof buf) == 1);
    CHECK(strcmp(buf, "/tmp/some-repo") == 0);
    CHECK(mt_settings_set_agent_command("claude --print") == 1);
    CHECK(mt_settings_get_agent_command(buf, sizeof buf) == 1);
    CHECK(strcmp(buf, "claude --print") == 0);
    CHECK(mt_settings_set_agent_args("--model x {prompt}") == 1);
    CHECK(mt_settings_get_agent_args(buf, sizeof buf) == 1);
    CHECK(strcmp(buf, "--model x {prompt}") == 0);
    CHECK(mt_settings_set_voice_wake("tether") == 1);
    CHECK(mt_settings_get_voice_wake(buf, sizeof buf) == 1);
    CHECK(strcmp(buf, "tether") == 0);

    /* --- agent_mode validation --- */
    CHECK(mt_settings_agent_mode_valid("oneshot") == 1);
    CHECK(mt_settings_agent_mode_valid("session") == 1);
    CHECK(mt_settings_agent_mode_valid("bogus") == 0);
    CHECK(mt_settings_agent_mode_valid("") == 0);
    CHECK(mt_settings_set_agent_mode("session") == 1);
    CHECK(mt_settings_get_agent_mode(buf, sizeof buf) == 1);
    CHECK(strcmp(buf, "session") == 0);
    CHECK(mt_settings_set_agent_mode("bogus") == 0);
    CHECK(mt_settings_get_agent_mode(buf, sizeof buf) == 1);
    CHECK(strcmp(buf, "session") == 0); /* unchanged after refusal */

    /* --- whole-struct save/load --- */
    MtSettings s;
    memset(&s, 0, sizeof s);
    snprintf(s.repo_dir, sizeof s.repo_dir, "/tmp/other-repo");
    snprintf(s.agent_command, sizeof s.agent_command, "agent-cmd");
    snprintf(s.agent_args, sizeof s.agent_args, "args here");
    snprintf(s.agent_mode, sizeof s.agent_mode, "oneshot");
    snprintf(s.voice_wake, sizeof s.voice_wake, "hey tether");
    /* Phase 3: a zeroed struct's empty transport/port are invalid
     * and a save must refuse them, so a well-formed struct sets
     * the Remote fields (as mt_settings_load's defaults do). */
    snprintf(s.agent_transport, sizeof s.agent_transport, "remote");
    snprintf(s.remote_target, sizeof s.remote_target, "bench2");
    snprintf(s.remote_host, sizeof s.remote_host, "100.64.1.2");
    snprintf(s.remote_port, sizeof s.remote_port, "9001");
    snprintf(s.remote_chatd_command, sizeof s.remote_chatd_command,
             "/opt/chatd/tether-chatd");
    CHECK(mt_settings_save(&s) == 1);
    MtSettings back;
    memset(&back, 0, sizeof back);
    CHECK(mt_settings_load(&back) == 1);
    CHECK(strcmp(back.repo_dir, "/tmp/other-repo") == 0);
    CHECK(strcmp(back.agent_command, "agent-cmd") == 0);
    CHECK(strcmp(back.agent_args, "args here") == 0);
    CHECK(strcmp(back.agent_mode, "oneshot") == 0);
    CHECK(strcmp(back.voice_wake, "hey tether") == 0);
    CHECK(strcmp(back.agent_transport, "remote") == 0);
    CHECK(strcmp(back.remote_target, "bench2") == 0);
    CHECK(strcmp(back.remote_host, "100.64.1.2") == 0);
    CHECK(strcmp(back.remote_port, "9001") == 0);
    CHECK(strcmp(back.remote_chatd_command, "/opt/chatd/tether-chatd") == 0);

    /* --- permission mode read from the server's tether.conf --- */
    char data_dir[1024], conf_path[1200];
    tether_data_dir(data_dir, sizeof data_dir);
    snprintf(conf_path, sizeof conf_path, "%s/tether.conf", data_dir);
    FILE *f = fopen(conf_path, "w");
    CHECK(f != NULL);
    if (f) {
        fputs("# comment\npermission_mode=always-allow\nother=x\n", f);
        fclose(f);
    }
    char mode[64];
    CHECK(mt_settings_read_permission_mode(mode, sizeof mode) == 1);
    CHECK(strcmp(mode, "always-allow") == 0);
    MtSettings with_perm;
    CHECK(mt_settings_load(&with_perm) == 1);
    CHECK(with_perm.permission_mode_known == 1);
    CHECK(strcmp(with_perm.permission_mode, "always-allow") == 0);
    remove(conf_path);
    CHECK(mt_settings_read_permission_mode(mode, sizeof mode) == 0);

    /* --- pure first-run checks over injected probes --- */
    MtFirstRunProbes good;
    memset(&good, 0, sizeof good);
    good.server_exe_present = 1;
    good.agent_command = "claude";
    good.repo_dir = "/tmp/some-repo";
    good.repo_dir_exists = 1;
    good.repo_is_git = 1;
    good.tailscale_present = 1;
    good.eagle_dll_present = 1;
    good.eagle_model_present = 1;
    MtCheckResult results[MT_CHECK_COUNT];
    int n = mt_first_run_run(&good, results, MT_CHECK_COUNT);
    /* Local mode (no agent_transport in the probes): only the
     * five base checks are reported; the Phase 3 Remote checks
     * are added only in remote mode (covered below). */
    CHECK(n == 5);
    for (int i = 0; i < n; i++) CHECK((int)results[i].id == i);
    CHECK(mt_first_run_all_pass(results, n) == 1);
    CHECK(mt_first_run_blocking_pass(results, n) == 1);

    MtFirstRunProbes bare;
    memset(&bare, 0, sizeof bare);
    n = mt_first_run_run(&bare, results, MT_CHECK_COUNT);
    CHECK(mt_first_run_all_pass(results, n) == 0);
    CHECK(mt_first_run_blocking_pass(results, n) == 0);
    CHECK(results[MT_CHECK_SERVER_EXE].ok == 0);
    CHECK(results[MT_CHECK_SERVER_EXE].blocking == 1);
    CHECK(results[MT_CHECK_SERVER_EXE].remedy[0] != '\0');
    CHECK(results[MT_CHECK_AGENT_CONFIGURED].ok == 0);
    CHECK(results[MT_CHECK_REPO_DIR].ok == 0);
    CHECK(results[MT_CHECK_TAILSCALE].ok == 0);

    /* Eagle Ear is the one non-blocking check: everything else
     * good, Eagle Ear absent -> blocking passes, all does not. */
    MtFirstRunProbes no_eagle = good;
    no_eagle.eagle_dll_present = 0;
    no_eagle.eagle_model_present = 0;
    n = mt_first_run_run(&no_eagle, results, MT_CHECK_COUNT);
    CHECK(results[MT_CHECK_EAGLE_EAR].ok == 0);
    CHECK(results[MT_CHECK_EAGLE_EAR].blocking == 0);
    CHECK(mt_first_run_blocking_pass(results, n) == 1);
    CHECK(mt_first_run_all_pass(results, n) == 0);

    /* A repo dir that exists but is not a git checkout fails the
     * repo check with a remedy. */
    MtFirstRunProbes no_git = good;
    no_git.repo_is_git = 0;
    MtCheckResult one;
    mt_check_repo_dir(&no_git, &one);
    CHECK(one.ok == 0);
    CHECK(one.remedy[0] != '\0');

    /* --- path helper --- */
    CHECK(mt_settings_path_exists(dir) == 1);
    CHECK(mt_settings_path_exists("/tmp/definitely-not-here-xyz") == 0);

    /* --- sign-in honesty surface --- */
    CHECK(strcmp(MT_SIGNIN_URL, "https://claude.ai/login") == 0);
    CHECK(strstr(MT_SIGNIN_TEXT, "browser") != NULL);
    CHECK(strstr(MT_SIGNIN_TEXT, "never") != NULL);
#ifndef _WIN32
    CHECK(mt_signin_open() == 0); /* no browser ask off Windows */
#endif

    /* --- shortcut table (seven views since Phase 4's U-07
     * Browser view; was six, when digit 7 asserted NULL) --- */
    CHECK(mt_shortcuts_count() >= 8);
    for (int d = 1; d <= 7; d++) {
        const MtShortcut *sc = mt_shortcut_for_view_key(d);
        CHECK(sc != NULL);
        if (sc) {
            CHECK(sc->action == MT_ACTION_SWITCH_VIEW);
            CHECK(sc->view == d - 1);
        }
    }
    CHECK(mt_shortcut_for_view_key(8) == NULL);
    CHECK(mt_shortcut_for_view_key(0) == NULL);
    int saw_send = 0, saw_ptt = 0;
    for (int i = 0; i < mt_shortcuts_count(); i++) {
        if (mt_shortcuts()[i].action == MT_ACTION_SEND) saw_send = 1;
        if (mt_shortcuts()[i].action == MT_ACTION_PUSH_TO_TALK)
            saw_ptt = 1;
    }
    CHECK(saw_send == 1);
    CHECK(saw_ptt == 1);

    /* --- settings view state: focus, typing, keys, save --- */
    MtSettingsView view;
    mt_settings_view_init(&view);
    CHECK(view.focus == -1);
    CHECK(mt_settings_char(&view, 'x') == 0); /* nothing focused */
    char *fb = mt_settings_field_buffer(&view, MT_FIELD_VOICE_WAKE,
                                        NULL);
    CHECK(fb != NULL);
    CHECK(mt_settings_field_buffer(&view, MT_FIELD_COUNT, NULL)
          == NULL);
    view.focus = MT_FIELD_VOICE_WAKE;
    size_t before = strlen(fb);
    CHECK(mt_settings_char(&view, '!') == 1);
    CHECK(strlen(fb) == before + 1);
    CHECK(mt_settings_char(&view, 8) == 1); /* backspace */
    CHECK(strlen(fb) == before);
    CHECK(mt_settings_key(&view, MT_SETTINGS_KEY_TAB)
          != MT_SETTINGS_CLICK_SAVED);
    CHECK(view.focus != MT_FIELD_VOICE_WAKE);
    mt_settings_key(&view, MT_SETTINGS_KEY_ESCAPE);
    CHECK(view.focus == -1);
    view.focus = MT_FIELD_REPO_DIR;
    CHECK(mt_settings_key(&view, MT_SETTINGS_KEY_ENTER)
          == MT_SETTINGS_CLICK_SAVED);
    CHECK(mt_settings_get_repo_dir(buf, sizeof buf) == 1);

    /* --- checklist card + settings paint return sane heights --- */
    struct MtDraw stub_draw;
    MtCheckResult all[MT_CHECK_COUNT];
    MtFirstRunProbes gp = good;
    int m = mt_first_run_run(&gp, all, MT_CHECK_COUNT);
    float card_h = mt_settings_paint_checklist_card(
        (MtDraw *)&stub_draw, all, m, 0.0f, 0.0f, 600.0f);
    CHECK(card_h > 0.0f);
    mt_settings_view_set_checks(&view, all, m);
    CHECK(view.check_count == m);
    float need = mt_settings_paint((MtDraw *)&stub_draw, &view,
                                   0.0f, 0.0f, 600.0f, 400.0f);
    CHECK(need > 0.0f);

    /* ===== Phase 3 Remote section (settings-remote crew) ===== */
    {
        char vbuf[1024];

        /* --- transport / port validation --- */
        CHECK(mt_settings_transport_valid("local") == 1);
        CHECK(mt_settings_transport_valid("remote") == 1);
        CHECK(mt_settings_transport_valid("bogus") == 0);
        CHECK(mt_settings_transport_valid("") == 0);
        CHECK(mt_settings_transport_valid(NULL) == 0);
        CHECK(mt_settings_remote_port_valid("8738") == 1);
        CHECK(mt_settings_remote_port_valid("1") == 1);
        CHECK(mt_settings_remote_port_valid("65535") == 1);
        CHECK(mt_settings_remote_port_valid("0") == 0);
        CHECK(mt_settings_remote_port_valid("65536") == 0);
        CHECK(mt_settings_remote_port_valid("abc") == 0);
        CHECK(mt_settings_remote_port_valid("87x8") == 0);
        CHECK(mt_settings_remote_port_valid("") == 0);
        CHECK(mt_settings_remote_port_valid(NULL) == 0);

        /* --- typed accessors round-trip --- */
        CHECK(mt_settings_set_agent_transport("remote") == 1);
        CHECK(mt_settings_get_agent_transport(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "remote") == 0);
        CHECK(mt_settings_set_agent_transport("bogus") == 0);
        CHECK(mt_settings_get_agent_transport(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "remote") == 0); /* unchanged after refusal */
        CHECK(mt_settings_set_remote_target("bench") == 1);
        CHECK(mt_settings_get_remote_target(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "bench") == 0);
        CHECK(mt_settings_set_remote_host("100.64.9.9") == 1);
        CHECK(mt_settings_get_remote_host(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "100.64.9.9") == 0);
        CHECK(mt_settings_set_remote_port("8738") == 1);
        CHECK(mt_settings_get_remote_port(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "8738") == 0);
        CHECK(mt_settings_set_remote_port("70000") == 0);
        CHECK(mt_settings_get_remote_port(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "8738") == 0); /* unchanged after refusal */
        CHECK(mt_settings_set_remote_chatd_command("/x/tether-chatd") == 1);
        CHECK(mt_settings_get_remote_chatd_command(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "/x/tether-chatd") == 0);

        /* --- load defaults when keys are absent --- */
        mt_config_set("agent_transport", "");
        mt_config_set("remote_target", "");
        mt_config_set("remote_port", "");
        mt_config_set("remote_host", "");
        mt_config_set("remote_chatd_command", "");
        MtSettings dfl;
        CHECK(mt_settings_load(&dfl) == 1);
        CHECK(strcmp(dfl.agent_transport, "local") == 0);
        CHECK(strcmp(dfl.remote_target, "bench") == 0);
        CHECK(strcmp(dfl.remote_port, "8738") == 0);
        CHECK(dfl.remote_host[0] == '\0');
        CHECK(dfl.remote_chatd_command[0] == '\0');

        /* --- save refusal: invalid transport or port writes
         * NOTHING (not even the unrelated fields) --- */
        MtSettings cur;
        CHECK(mt_settings_load(&cur) == 1);
        MtSettings bad = cur;
        snprintf(bad.repo_dir, sizeof bad.repo_dir, "/tmp/sentinel-repo");
        snprintf(bad.agent_transport, sizeof bad.agent_transport, "bogus");
        CHECK(mt_settings_save(&bad) == 0);
        CHECK(mt_settings_get_repo_dir(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, cur.repo_dir) == 0);
        bad = cur;
        snprintf(bad.repo_dir, sizeof bad.repo_dir, "/tmp/sentinel-repo");
        snprintf(bad.remote_port, sizeof bad.remote_port, "99999");
        CHECK(mt_settings_save(&bad) == 0);
        CHECK(mt_settings_get_repo_dir(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, cur.repo_dir) == 0);

        /* --- transport switch guard through the view --- */
        MtSettingsView gv;
        mt_settings_view_init(&gv);
        CHECK(strcmp(gv.settings.agent_transport, "local") == 0);
        snprintf(gv.settings.agent_transport,
                 sizeof gv.settings.agent_transport, "remote");
        gv.turn_running = 1;
        CHECK(mt_settings_key(&gv, MT_SETTINGS_KEY_ENTER)
              == MT_SETTINGS_CLICK_SAVE_FAILED);
        CHECK(strcmp(gv.status,
                     "Stop the running turn before switching transports")
              == 0);
        CHECK(mt_settings_get_agent_transport(vbuf, sizeof vbuf) == 0 ||
              strcmp(vbuf, "remote") != 0); /* nothing was written */
        gv.turn_running = 0;
        CHECK(mt_settings_key(&gv, MT_SETTINGS_KEY_ENTER)
              == MT_SETTINGS_CLICK_SAVED);
        CHECK(mt_settings_get_agent_transport(vbuf, sizeof vbuf) == 1);
        CHECK(strcmp(vbuf, "remote") == 0);
        /* Same-transport save while a turn runs is not guarded. */
        gv.turn_running = 1;
        CHECK(mt_settings_key(&gv, MT_SETTINGS_KEY_ENTER)
              == MT_SETTINGS_CLICK_SAVED);
        gv.turn_running = 0;
        /* Restore local for the sections below. */
        CHECK(mt_settings_set_agent_transport("local") == 1);

        /* --- token presence against the temp data dir --- */
        char dd[1024], tok_path[1200], conf_file[1200];
        tether_data_dir(dd, sizeof dd);
        snprintf(tok_path, sizeof tok_path, "%s/chat-token.txt", dd);
        snprintf(conf_file, sizeof conf_file, "%s/tether-app.conf", dd);
        remove(tok_path);
        CHECK(mt_settings_chat_token_set() == 0);
        CHECK(mt_settings_chat_token_set_in(dd) == 0);
        CHECK(mt_settings_chat_token_set_in("/tmp/definitely-not-here-xyz") == 0);
        FILE *tf = fopen(tok_path, "w");
        CHECK(tf != NULL);
        if (tf) { fputs("  \n\t \n", tf); fclose(tf); }
        CHECK(mt_settings_chat_token_set() == 0); /* whitespace only */
        tf = fopen(tok_path, "w");
        CHECK(tf != NULL);
        if (tf) { fputs("abc\n", tf); fclose(tf); }
        CHECK(mt_settings_chat_token_set() == 1);
        remove(tok_path);
        CHECK(mt_settings_chat_token_set() == 0);

        /* --- mint: 32 hex chars, file written, presence set,
         * and the value never lands in tether-app.conf --- */
        char hex[64];
        CHECK(mt_settings_mint_chat_token(hex, sizeof hex) == 1);
        CHECK(strlen(hex) == 32);
        int all_hex = 1;
        for (int i = 0; i < 32; i++)
            if (!((hex[i] >= '0' && hex[i] <= '9') ||
                  (hex[i] >= 'a' && hex[i] <= 'f')))
                all_hex = 0;
        CHECK(all_hex == 1);
        CHECK(mt_settings_chat_token_set() == 1);
        {
            char filebuf[4096];
            FILE *cf = fopen(conf_file, "rb");
            CHECK(cf != NULL);
            size_t cn = cf ? fread(filebuf, 1, sizeof filebuf - 1, cf) : 0;
            if (cf) fclose(cf);
            filebuf[cn] = '\0';
            CHECK(strstr(filebuf, hex) == NULL);
            FILE *kf = fopen(tok_path, "rb");
            CHECK(kf != NULL);
            size_t kn = kf ? fread(filebuf, 1, sizeof filebuf - 1, kf) : 0;
            if (kf) fclose(kf);
            filebuf[kn] = '\0';
            CHECK(strstr(filebuf, hex) != NULL);
        }

        /* --- replace: trims, writes, refuses junk --- */
        CHECK(mt_settings_replace_chat_token("  bench-token-123 \n") == 1);
        {
            char filebuf[256];
            FILE *kf = fopen(tok_path, "rb");
            CHECK(kf != NULL);
            size_t kn = kf ? fread(filebuf, 1, sizeof filebuf - 1, kf) : 0;
            if (kf) fclose(kf);
            filebuf[kn] = '\0';
            CHECK(strcmp(filebuf, "bench-token-123\n") == 0);
        }
        CHECK(mt_settings_replace_chat_token("") == 0);
        CHECK(mt_settings_replace_chat_token("   \n") == 0);
        CHECK(mt_settings_replace_chat_token("has space inside") == 0);
        CHECK(mt_settings_chat_token_set() == 1); /* old value kept */

        /* --- view token buttons: Generate shows once, save
         * clears it; Replace clears the field immediately --- */
        MtSettingsView tv;
        mt_settings_view_init(&tv);
        struct MtDraw stub2;
        float ph = mt_settings_paint((MtDraw *)&stub2, &tv, 0.0f, 0.0f,
                                     600.0f, 400.0f);
        CHECK(ph > 0.0f);
        CHECK(tv.tokgen_w > 0.0f && tv.tokrep_w > 0.0f);
        CHECK(tv.remote_status[0] != '\0');
        CHECK(mt_settings_click(&tv, tv.tokgen_x + 4.0f,
                                tv.tokgen_y + 4.0f)
              == MT_SETTINGS_CLICK_TOKEN_GENERATED);
        CHECK(tv.show_token_once == 1);
        CHECK(strlen(tv.token_once) == 32);
        CHECK(mt_settings_key(&tv, MT_SETTINGS_KEY_ENTER)
              == MT_SETTINGS_CLICK_SAVED);
        CHECK(tv.show_token_once == 0);
        CHECK(tv.token_once[0] == '\0');
        snprintf(tv.token_replace, sizeof tv.token_replace,
                 "pasted-token-9");
        mt_settings_paint((MtDraw *)&stub2, &tv, 0.0f, 0.0f,
                          600.0f, 400.0f);
        CHECK(mt_settings_click(&tv, tv.tokrep_x + 4.0f,
                                tv.tokrep_y + 4.0f)
              == MT_SETTINGS_CLICK_TOKEN_REPLACED);
        CHECK(tv.token_replace[0] == '\0'); /* cleared immediately */
        CHECK(mt_settings_chat_token_set() == 1);
        /* Transport field toggles on click. */
        mt_settings_paint((MtDraw *)&stub2, &tv, 0.0f, 0.0f,
                          600.0f, 400.0f);
        const char *before_t = tv.settings.agent_transport;
        char was_remote = strcmp(before_t, "remote") == 0;
        CHECK(mt_settings_click(&tv,
                                tv.field_x[MT_FIELD_TRANSPORT] + 4.0f,
                                tv.field_y[MT_FIELD_TRANSPORT] + 4.0f)
              == MT_SETTINGS_CLICK_FIELD);
        CHECK(strcmp(tv.settings.agent_transport,
                     was_remote ? "local" : "remote") == 0);
        remove(tok_path);

        /* --- first-run Remote checks: remote mode only --- */
        MtFirstRunProbes rp;
        memset(&rp, 0, sizeof rp);
        rp.server_exe_present = 1;
        rp.agent_command = "claude";
        rp.repo_dir = "/tmp/some-repo";
        rp.repo_dir_exists = 1;
        rp.repo_is_git = 1;
        rp.tailscale_present = 1;
        rp.eagle_dll_present = 1;
        rp.eagle_model_present = 1;
        rp.agent_transport = "remote";
        rp.chat_token_set = 1;
        rp.chatd_exe_present = 1;
        rp.remote_host = "100.64.1.2";
        MtCheckResult rr[MT_CHECK_COUNT];
        int rn = mt_first_run_run(&rp, rr, MT_CHECK_COUNT);
        CHECK(rn == MT_CHECK_COUNT);
        for (int i = 0; i < rn; i++) CHECK((int)rr[i].id == i);
        CHECK(rr[MT_CHECK_REMOTE_TOKEN].ok == 1);
        CHECK(rr[MT_CHECK_REMOTE_CHATD].ok == 1);
        CHECK(rr[MT_CHECK_REMOTE_HOST].ok == 1);
        CHECK(rr[MT_CHECK_REMOTE_TOKEN].blocking == 0);
        CHECK(rr[MT_CHECK_REMOTE_CHATD].blocking == 0);
        CHECK(rr[MT_CHECK_REMOTE_HOST].blocking == 0);
        CHECK(mt_first_run_all_pass(rr, rn) == 1);

        /* Remote checks failing: reported, never blocking. */
        rp.chat_token_set = 0;
        rp.chatd_exe_present = 0;
        rp.remote_host = "192.168.1.10";
        rn = mt_first_run_run(&rp, rr, MT_CHECK_COUNT);
        CHECK(rn == MT_CHECK_COUNT);
        CHECK(rr[MT_CHECK_REMOTE_TOKEN].ok == 0);
        CHECK(rr[MT_CHECK_REMOTE_TOKEN].remedy[0] != '\0');
        CHECK(strstr(rr[MT_CHECK_REMOTE_TOKEN].remedy,
                     "Remote section of Settings") != NULL);
        CHECK(rr[MT_CHECK_REMOTE_CHATD].ok == 0);
        CHECK(strstr(rr[MT_CHECK_REMOTE_CHATD].remedy,
                     "tether-chatd.exe") != NULL);
        CHECK(rr[MT_CHECK_REMOTE_HOST].ok == 0);
        CHECK(strstr(rr[MT_CHECK_REMOTE_HOST].name,
                     "format check only") != NULL);
        CHECK(strstr(rr[MT_CHECK_REMOTE_HOST].detail,
                     "format check only") != NULL);
        CHECK(strstr(rr[MT_CHECK_REMOTE_HOST].remedy,
                     "Tailscale") != NULL);
        CHECK(mt_first_run_blocking_pass(rr, rn) == 1);
        CHECK(mt_first_run_all_pass(rr, rn) == 0);

        /* Host format edges: 100.64.0.0/10 boundaries, a LAN
         * address, a name, and malformed values. */
        static const struct { const char *host; int ok; } hosts[] = {
            { "100.64.0.0", 1 }, { "100.64.1.2", 1 },
            { "100.127.255.255", 1 }, { "100.100.100.100", 1 },
            { "100.63.255.255", 0 }, { "100.128.0.0", 0 },
            { "192.168.1.10", 0 }, { "10.0.0.5", 0 },
            { "bench", 0 }, { "", 0 }, { "100.64.1", 0 },
            { "100.64.1.256", 0 }, { "100.64.1.2.3", 0 },
            { "100.64.1.x", 0 }, { "100.64.01.2", 1 },
        };
        for (size_t i = 0; i < sizeof hosts / sizeof hosts[0]; i++) {
            MtFirstRunProbes hp = rp;
            hp.remote_host = hosts[i].host;
            MtCheckResult one_r;
            mt_check_remote_host(&hp, &one_r);
            CHECK(one_r.ok == hosts[i].ok);
        }
        {
            MtCheckResult one_r;
            mt_check_remote_host(NULL, &one_r);
            CHECK(one_r.ok == 0);
        }

        /* Probe filler: transport/host point at the settings,
         * chatd honors remote_chatd_command, token presence is
         * computed from the data dir. */
        MtSettings ps;
        CHECK(mt_settings_load(&ps) == 1);
        snprintf(ps.agent_transport, sizeof ps.agent_transport, "remote");
        snprintf(ps.remote_host, sizeof ps.remote_host, "100.64.1.2");
        snprintf(ps.remote_chatd_command,
                 sizeof ps.remote_chatd_command, "%s", dd);
        char rb[1024], ab[512];
        MtFirstRunProbes fp;
        mt_first_run_probe(&fp, dd, &ps, NULL, rb, sizeof rb,
                           ab, sizeof ab);
        CHECK(fp.agent_transport != NULL);
        CHECK(fp.agent_transport &&
              strcmp(fp.agent_transport, "remote") == 0);
        CHECK(fp.remote_host && strcmp(fp.remote_host, "100.64.1.2") == 0);
        CHECK(fp.chatd_exe_present == 1); /* dd exists as a path */
        CHECK(fp.chat_token_set == 0);    /* token removed above */

        /* The live status line's text source is remote.c's
         * remote_status_text (its platform-neutral core, linked
         * into this test by the Phase 3 line in
         * docs/integration-settings-remote.md); the status texts
         * themselves, including the tools-leg sub-state in the
         * TOOLS_DOWN text, are covered by tests/test_remote.c.
         * The native paint above already proved the line renders
         * (tv.remote_status was non-empty). */
    }

    /* --- Dictation toggle labels (wiring pass, item 3) --- */
    {
        /* The control is a click toggle, so neither user-visible
         * name may say push-to-talk: the shortcut table's
         * Ctrl+Alt+Space row and the keyboard section's row
         * name (keys.c) both read "Dictation toggle". */
        const MtShortcut *ptt = NULL;
        for (int i = 0; i < mt_shortcuts_count(); i++)
            if (mt_shortcuts()[i].action == MT_ACTION_PUSH_TO_TALK)
                ptt = &mt_shortcuts()[i];
        CHECK(ptt != NULL);
        CHECK(ptt && strcmp(ptt->action_text,
                            "Dictation toggle (voice dictation)")
                     == 0);
        CHECK(strcmp(mt_keyact_name(MT_KEYACT_TALK),
                     "Dictation toggle") == 0);
    }

    /* --- Eagle Ear model probe: the loader's rules (wiring
     * pass, items 1 and 2) --- */
    {
        /* Fixture: <dir>/appdir/models/parakeet-tdt-0.6b-v2, the
         * engine's default model location beside the app. */
        char appdir[1200], models[1200], mdir[1200];
        char wts[1200], tok[1200], fake[1200];
        snprintf(appdir, sizeof appdir, "%s/appdir", dir);
        mkdir(appdir, 0700);
        snprintf(models, sizeof models, "%s/models", appdir);
        mkdir(models, 0700);
        snprintf(mdir, sizeof mdir, "%s/parakeet-tdt-0.6b-v2",
                 models);
        mkdir(mdir, 0700);

        MtSettings ps2;
        CHECK(mt_settings_load(&ps2) == 1);
        char rb2[1024], ab2[512];
        MtFirstRunProbes fp2;

        /* An empty model folder is not a model, by either the
         * fallback (NULL dir) or the explicit dir the window
         * hands in from voice_model_dir(). */
        mt_first_run_probe(&fp2, appdir, &ps2, NULL,
                           rb2, sizeof rb2, ab2, sizeof ab2);
        CHECK(fp2.eagle_model_present == 0);
        mt_first_run_probe(&fp2, appdir, &ps2, mdir,
                           rb2, sizeof rb2, ab2, sizeof ab2);
        CHECK(fp2.eagle_model_present == 0);

        /* Weights alone: the loader also requires a tokenizer. */
        snprintf(wts, sizeof wts, "%s/model_weights.safetensors",
                 mdir);
        CHECK(write_text_file(wts, "x") == 1);
        mt_first_run_probe(&fp2, appdir, &ps2, NULL,
                           rb2, sizeof rb2, ab2, sizeof ab2);
        CHECK(fp2.eagle_model_present == 0);

        /* A tokenizer file whose name ENDS in tokenizer.model
         * completes the folder (the loader's suffix rule), in
         * both the fallback and the explicit-dir probe. */
        snprintf(tok, sizeof tok, "%s/parakeet-tokenizer.model",
                 mdir);
        CHECK(write_text_file(tok, "x") == 1);
        mt_first_run_probe(&fp2, appdir, &ps2, NULL,
                           rb2, sizeof rb2, ab2, sizeof ab2);
        CHECK(fp2.eagle_model_present == 1);
        mt_first_run_probe(&fp2, appdir, &ps2, mdir,
                           rb2, sizeof rb2, ab2, sizeof ab2);
        CHECK(fp2.eagle_model_present == 1);

        /* Any *.safetensors name is weights, not only
         * model_weights.safetensors. */
        remove(wts);
        snprintf(wts, sizeof wts, "%s/shard-0001.safetensors",
                 mdir);
        CHECK(write_text_file(wts, "x") == 1);
        mt_first_run_probe(&fp2, appdir, &ps2, NULL,
                           rb2, sizeof rb2, ab2, sizeof ab2);
        CHECK(fp2.eagle_model_present == 1);

        /* A DIRECTORY named like a weights file is not a file. */
        remove(wts);
        snprintf(fake, sizeof fake, "%s/fake.safetensors", mdir);
        mkdir(fake, 0700);
        mt_first_run_probe(&fp2, appdir, &ps2, NULL,
                           rb2, sizeof rb2, ab2, sizeof ab2);
        CHECK(fp2.eagle_model_present == 0);
        rmdir(fake);
        remove(tok);
    }

    /* --- minimize_to_tray: parse, normalize, toggle (wiring
     * pass, item 5) --- */
    {
        char raw[16];
        MtSettings ms;
        /* An absent key loads as off. */
        CHECK(mt_config_set("minimize_to_tray", "") == 1);
        CHECK(mt_settings_load(&ms) == 1);
        CHECK(strcmp(ms.minimize_to_tray, "off") == 0);
        /* Every on-spelling loads as "on" (mt_tray_flag_on). */
        static const char *const on_words[] = {
            "on", "1", "true", "yes", "ON", "Yes"
        };
        for (size_t i = 0; i < sizeof on_words / sizeof on_words[0];
             i++) {
            CHECK(mt_config_set("minimize_to_tray",
                                on_words[i]) == 1);
            CHECK(mt_settings_load(&ms) == 1);
            CHECK(strcmp(ms.minimize_to_tray, "on") == 0);
        }
        /* Anything else is off. */
        CHECK(mt_config_set("minimize_to_tray", "banana") == 1);
        CHECK(mt_settings_load(&ms) == 1);
        CHECK(strcmp(ms.minimize_to_tray, "off") == 0);
        /* Save stores the normalized spelling, whatever the
         * struct was left holding. */
        snprintf(ms.minimize_to_tray, sizeof ms.minimize_to_tray,
                 "yes");
        CHECK(mt_settings_save(&ms) == 1);
        CHECK(mt_config_get("minimize_to_tray", raw,
                            sizeof raw) == 1);
        CHECK(strcmp(raw, "on") == 0);
        snprintf(ms.minimize_to_tray, sizeof ms.minimize_to_tray,
                 "off");
        CHECK(mt_settings_save(&ms) == 1);
        CHECK(mt_config_get("minimize_to_tray", raw,
                            sizeof raw) == 1);
        CHECK(strcmp(raw, "off") == 0);

        /* The view: the field is backed by the settings value,
         * a click toggles it, and Save writes the toggled value
         * through (the window re-reads the key on save). */
        MtSettingsView mv2;
        mt_settings_view_init(&mv2);
        CHECK(strcmp(mv2.settings.minimize_to_tray, "off") == 0);
        char *mb = mt_settings_field_buffer(
            &mv2, MT_FIELD_MINIMIZE_TO_TRAY, NULL);
        CHECK(mb != NULL);
        CHECK(mb == mv2.settings.minimize_to_tray);
        struct MtDraw stub3;
        mt_settings_paint((MtDraw *)&stub3, &mv2, 0.0f, 0.0f,
                          600.0f, 400.0f);
        CHECK(mv2.field_w[MT_FIELD_MINIMIZE_TO_TRAY] > 0.0f);
        CHECK(mt_settings_click(
                  &mv2,
                  mv2.field_x[MT_FIELD_MINIMIZE_TO_TRAY] + 4.0f,
                  mv2.field_y[MT_FIELD_MINIMIZE_TO_TRAY] + 4.0f)
              == MT_SETTINGS_CLICK_FIELD);
        CHECK(strcmp(mv2.settings.minimize_to_tray, "on") == 0);
        CHECK(mt_settings_key(&mv2, MT_SETTINGS_KEY_ENTER)
              == MT_SETTINGS_CLICK_SAVED);
        CHECK(mt_config_get("minimize_to_tray", raw,
                            sizeof raw) == 1);
        CHECK(strcmp(raw, "on") == 0);
        /* Leave the key off for the sections below. */
        CHECK(mt_config_set("minimize_to_tray", "off") == 1);
    }

    /* --- Server setup section (in-app setup) --- */
    {
        char conf[1200];
        snprintf(conf, sizeof conf, "%s/tether.conf", dir);
        /* A fresh, known fixture: a hand-set token (as placed
         * by hand on a real machine) plus unrelated keys the
         * surface must never disturb. */
        CHECK(write_text_file(conf,
            "# hand-maintained tether.conf\n"
            "permission_mode=ask-first\n"
            "pairing_token=hand-set-token-abc\n"
            "listen=off\n"
            "browser_exe=/opt/browser/browser\n") == 1);
        char rootdir[1200];
        snprintf(rootdir, sizeof rootdir, "%s/srvroot", dir);
        mkdir(rootdir, 0700);

        MtDraw d;
        MtSettingsView sv;
        memset(&d, 0, sizeof d);
        memset(&sv, 0, sizeof sv);
        mt_settings_view_init(&sv);
        /* Init read the fixture: the hand-set token is
         * detected (presence only), the pending state seeds
         * from the file. */
        CHECK(sv.srv_applied.token_set == 1);
        CHECK(sv.srv_applied.listen_enabled == 0);
        CHECK(sv.srv_applied.listen_port == 8737);
        CHECK(sv.srv_root_count == 0);
        float th = mt_settings_paint(&d, &sv, 20.0f, 20.0f, 760.0f, 100000.0f);
        CHECK(th > 0.0f);
        CHECK(sv.srv_tokgen_w > 0.0f && sv.srv_apply_w > 0.0f);

        /* The regeneration warning path: with a token already
         * set, the first Generate click only arms the warning
         * and the file is untouched. */
        MtSettingsClick c = mt_settings_click(
            &sv, sv.srv_tokgen_x + 5.0f, sv.srv_tokgen_y + 5.0f);
        CHECK(c == MT_SETTINGS_CLICK_NONE);
        CHECK(sv.srv_token_armed == 1);
        CHECK(strstr(sv.srv_status, "invalidates") != NULL);
        char *text = read_text_file(conf);
        CHECK(text != NULL &&
              strstr(text, "pairing_token=hand-set-token-abc") != NULL);
        free(text);
        /* The second click is the confirmed regeneration. */
        c = mt_settings_click(&sv, sv.srv_tokgen_x + 5.0f,
                              sv.srv_tokgen_y + 5.0f);
        CHECK(c == MT_SETTINGS_CLICK_SRV_TOKEN_GENERATED);
        CHECK(sv.srv_show_token_once == 1);
        CHECK(strlen(sv.srv_token_once) == 32);
        CHECK(sv.srv_token_armed == 0);
        text = read_text_file(conf);
        CHECK(text != NULL && strstr(text, "hand-set-token-abc") == NULL);
        CHECK(text != NULL &&
              strstr(text, "permission_mode=ask-first") != NULL);
        CHECK(text != NULL &&
              strstr(text, "browser_exe=/opt/browser/browser") != NULL);
        free(text);
        /* The server's real loader reads the minted token. */
        TetherConfig cfg;
        CHECK(tether_config_load(&cfg) == 1);
        CHECK(strcmp(cfg.pairing_token, sv.srv_token_once) == 0);
        /* Show-once discipline: leaving Settings clears it. */
        mt_settings_clear_srv_token_once(&sv);
        CHECK(sv.srv_show_token_once == 0);
        CHECK(sv.srv_token_once[0] == '\0');

        /* Replace with a pasted token: the paste plus the
         * click is the explicit act, the buffer is cleared,
         * and the loader agrees. */
        snprintf(sv.srv_token_replace, sizeof sv.srv_token_replace,
                 "pasted-token-xyz");
        mt_settings_paint(&d, &sv, 20.0f, 20.0f, 760.0f, 100000.0f);
        c = mt_settings_click(&sv, sv.srv_tokrep_x + 5.0f,
                              sv.srv_tokrep_y + 5.0f);
        CHECK(c == MT_SETTINGS_CLICK_SRV_TOKEN_REPLACED);
        CHECK(sv.srv_token_replace[0] == '\0');
        CHECK(tether_config_load(&cfg) == 1);
        CHECK(strcmp(cfg.pairing_token, "pasted-token-xyz") == 0);

        /* Apply: a root added through the same helper the
         * window's folder picker feeds, the listener toggled
         * on, a new port; the loader must read all of it, and
         * the unrelated keys survive. */
        CHECK(mt_settings_view_srv_add_root(&sv, rootdir) == 1);
        CHECK(mt_settings_view_srv_add_root(&sv, rootdir) == 0);
        mt_settings_paint(&d, &sv, 20.0f, 20.0f, 760.0f, 100000.0f);
        c = mt_settings_click(&sv, sv.srv_listen_x + 5.0f,
                              sv.srv_listen_y + 5.0f);
        CHECK(c == MT_SETTINGS_CLICK_NONE);
        CHECK(sv.srv_listen_on == 1);
        snprintf(sv.srv_port, sizeof sv.srv_port, "9999");
        c = mt_settings_click(&sv, sv.srv_apply_x + 5.0f,
                              sv.srv_apply_y + 5.0f);
        CHECK(c == MT_SETTINGS_CLICK_SRV_APPLIED);
        CHECK(tether_config_load(&cfg) == 1);
        CHECK(cfg.listen_enabled == 1);
        CHECK(cfg.listen_port == 9999);
        CHECK(cfg.file_root_count == 1);
        char canon[1200];
        CHECK(tether_canonicalize(rootdir, canon, sizeof canon) == 1);
        CHECK(cfg.file_root_count == 1 &&
              strcmp(cfg.file_roots[0], canon) == 0);
        CHECK(strcmp(cfg.pairing_token, "pasted-token-xyz") == 0);
        text = read_text_file(conf);
        CHECK(text != NULL &&
              strstr(text, "permission_mode=ask-first") != NULL);
        free(text);

        /* An invalid port refuses the Apply, writes nothing. */
        snprintf(sv.srv_port, sizeof sv.srv_port, "0");
        c = mt_settings_click(&sv, sv.srv_apply_x + 5.0f,
                              sv.srv_apply_y + 5.0f);
        CHECK(c == MT_SETTINGS_CLICK_NONE);
        CHECK(tether_config_load(&cfg) == 1);
        CHECK(cfg.listen_port == 9999);

        /* Add folder hands the click to the window's picker. */
        mt_settings_paint(&d, &sv, 20.0f, 20.0f, 760.0f, 100000.0f);
        c = mt_settings_click(&sv, sv.srv_addroot_x + 5.0f,
                              sv.srv_addroot_y + 5.0f);
        CHECK(c == MT_SETTINGS_CLICK_SRV_PICK_ROOT);
    }

    /* --- Setup wizard model (face pass) --- */
    {
        MtSrvConf srv;
        MtSetupStep steps[MT_STEP_COUNT];
        MtSetupVerdict verdict;

        /* A fresh machine: nothing set, not connected, mode
         * unknown (the server default is what the line must
         * report). Steps 1-4 all need something; the verdict
         * names every missing piece and nothing else. */
        memset(&srv, 0, sizeof srv);
        srv.listen_port = 8737;
        mt_setup_steps(&srv, "", 0, 0, "", "", steps, &verdict);
        CHECK(steps[MT_STEP_SERVER].ok == 0);
        CHECK(strstr(steps[MT_STEP_SERVER].line,
                     "Not connected yet") != NULL);
        CHECK(steps[MT_STEP_TOKEN].ok == 0);
        CHECK(steps[MT_STEP_FILE_ROOT].ok == 0);
        CHECK(steps[MT_STEP_LISTENER].ok == 0);
        CHECK(steps[MT_STEP_PERMISSION_MODE].ok == 1);
        CHECK(strstr(steps[MT_STEP_PERMISSION_MODE].line,
                     "Ask-first") != NULL);
        CHECK(verdict.config_ready == 0);
        CHECK(verdict.ready == 0);
        CHECK(strstr(verdict.line, "Still to do:") != NULL);
        CHECK(strstr(verdict.line, "pairing token") != NULL);
        CHECK(strstr(verdict.line, "file folder") != NULL);
        CHECK(strstr(verdict.line, "listener") != NULL);

        /* Complete configuration, connected: ready, and the
         * lines carry the facts (version, address and port). */
        srv.token_set = 1;
        srv.listen_enabled = 1;
        srv.file_root_count = 1;
        mt_setup_steps(&srv, "ask-first", 1, 1, "0.2.0",
                       "100.78.168.24", steps, &verdict);
        CHECK(steps[MT_STEP_SERVER].ok == 1);
        CHECK(strstr(steps[MT_STEP_SERVER].line, "0.2.0") != NULL);
        CHECK(steps[MT_STEP_TOKEN].ok == 1);
        CHECK(strstr(steps[MT_STEP_TOKEN].line, "never shown")
              != NULL);
        CHECK(steps[MT_STEP_FILE_ROOT].ok == 1);
        CHECK(steps[MT_STEP_LISTENER].ok == 1);
        CHECK(strstr(steps[MT_STEP_LISTENER].line,
                     "100.78.168.24:8737") != NULL);
        CHECK(verdict.config_ready == 1);
        CHECK(verdict.ready == 1);
        CHECK(strstr(verdict.line, "You are ready") != NULL);
        CHECK(strstr(verdict.line, "ask you first") != NULL);

        /* Complete but not connected: the verdict is the one
         * remaining act, in plain words. */
        mt_setup_steps(&srv, "ask-first", 1, 0, "", "", steps,
                       &verdict);
        CHECK(verdict.config_ready == 1);
        CHECK(verdict.ready == 0);
        CHECK(strstr(verdict.line, "Setup is complete") != NULL);
        CHECK(strstr(verdict.line, "Connect") != NULL);
        /* No recorded tailnet address: the line names it in
         * words instead of printing a blank. */
        CHECK(strstr(steps[MT_STEP_LISTENER].line,
                     "Tailscale address") != NULL);

        /* Token only: the verdict names just what is missing. */
        memset(&srv, 0, sizeof srv);
        srv.listen_port = 8737;
        srv.token_set = 1;
        mt_setup_steps(&srv, "ask-first", 1, 0, "", "", steps,
                       &verdict);
        CHECK(strstr(verdict.line, "pairing token") == NULL);
        CHECK(strstr(verdict.line, "file folder") != NULL);
        CHECK(strstr(verdict.line, "listener") != NULL);

        /* Always-allow is reported as itself, never dressed as
         * ask-first, in both the step and the verdict. */
        srv.listen_enabled = 1;
        srv.file_root_count = 1;
        mt_setup_steps(&srv, "always-allow", 1, 1, "0.2.0", "",
                       steps, &verdict);
        CHECK(strstr(steps[MT_STEP_PERMISSION_MODE].line,
                     "Always-allow") != NULL);
        CHECK(verdict.ready == 1);
        CHECK(strstr(verdict.line, "without asking") != NULL);
    }

    /* --- Remote status line: consistent with the transport
     * (face pass; JD's 2026-12-14 screenshot showed the field
     * reading "local" while the line claimed remote chat was
     * selected) --- */
    {
        MtSettings s;
        char out[512];
        const char *live =
            "Remote chat is selected, but no endpoint is "
            "configured. Set the target and a chat pairing "
            "token in Settings, or switch back to the local "
            "agent.";
        memset(&s, 0, sizeof s);
        snprintf(s.agent_transport, sizeof s.agent_transport,
                 "local");
        mt_settings_remote_status_line(&s, live, out, sizeof out);
        CHECK(strstr(out, "local agent is selected") != NULL);
        CHECK(strstr(out, "Remote chat is selected") == NULL);
        snprintf(s.agent_transport, sizeof s.agent_transport,
                 "remote");
        mt_settings_remote_status_line(&s, live, out, sizeof out);
        CHECK(strcmp(out, live) == 0);
        mt_settings_remote_status_line(NULL, live, out, sizeof out);
        CHECK(strstr(out, "local agent is selected") != NULL);
    }

    printf("test_settings: %d checks, %d failures\n",
           g_checks, g_failures);
    return g_failures ? 1 : 0;
}
