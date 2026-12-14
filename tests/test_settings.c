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
    CHECK(mt_settings_save(&s) == 1);
    MtSettings back;
    memset(&back, 0, sizeof back);
    CHECK(mt_settings_load(&back) == 1);
    CHECK(strcmp(back.repo_dir, "/tmp/other-repo") == 0);
    CHECK(strcmp(back.agent_command, "agent-cmd") == 0);
    CHECK(strcmp(back.agent_args, "args here") == 0);
    CHECK(strcmp(back.agent_mode, "oneshot") == 0);
    CHECK(strcmp(back.voice_wake, "hey tether") == 0);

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
    CHECK(n == MT_CHECK_COUNT);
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

    printf("test_settings: %d checks, %d failures\n",
           g_checks, g_failures);
    return g_failures ? 1 : 0;
}
