/* test_surfaces.c - native unit test for the Phase 4 app
 * surfaces: palette files (F-38/U-16), rebindable keys (F-43),
 * the account popover model (U-15), and the tray menu model
 * (U-13). Links the four modules + app/config.c + server/core.c
 * with draw stubs, config round-trips through a real
 * tether-app.conf under a temp MUSE_TETHER_HOME. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../app/palette_file.h"
#include "../app/keys.h"
#include "../app/account.h"
#include "../app/tray.h"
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
    return font_size * 1.25f * (1.0f + (float)(strlen(utf8) / 48));
}

static int g_checks = 0, g_failures = 0;
#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static int color_eq(MtColor a, MtColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

int main(void) {
    char tmpl[] = "/tmp/tether-surfaces-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { printf("test_surfaces: no temp dir\n"); return 1; }
    setenv("MUSE_TETHER_HOME", dir, 1);
    char err[256], buf[256];

    /* ---------- F-38: palette files ---------- */
    MtPalette dark, light, p;
    mt_palette_dark(&dark);
    mt_palette_light(&light);
    CHECK(color_eq(dark.canvas, (MtColor)MT_COLOR(14, 19, 25)));
    CHECK(!color_eq(dark.canvas, light.canvas));
    CHECK(!color_eq(dark.text, light.text));
    mt_palette_for_appearance(&p, MT_APPEARANCE_LIGHT, 1);
    CHECK(color_eq(p.canvas, light.canvas));
    mt_palette_for_appearance(&p, MT_APPEARANCE_SYSTEM, 1);
    CHECK(color_eq(p.canvas, dark.canvas));
    mt_palette_for_appearance(&p, MT_APPEARANCE_SYSTEM, 0);
    CHECK(color_eq(p.canvas, light.canvas));
    CHECK(mt_appearance_parse("light") == MT_APPEARANCE_LIGHT);
    CHECK(mt_appearance_parse("bogus") == MT_APPEARANCE_DARK);
    CHECK(strcmp(mt_appearance_name(MT_APPEARANCE_SYSTEM), "system") == 0);

    /* partial override: only the accent changes */
    p = dark;
    CHECK(mt_palette_parse("# mine\naccent = #FF0000\n", &p, err, sizeof err) == 1);
    CHECK(color_eq(p.accent, (MtColor)MT_COLOR(255, 0, 0)));
    CHECK(color_eq(p.canvas, dark.canvas));
    /* R,G,B form */
    p = dark;
    CHECK(mt_palette_parse("text = 1, 2, 3\n", &p, err, sizeof err) == 1);
    CHECK(color_eq(p.text, (MtColor)MT_COLOR(1, 2, 3)));
    /* invalid files refused whole, previous kept */
    p = dark;
    CHECK(mt_palette_parse("accent = banana\n", &p, err, sizeof err) == 0);
    CHECK(err[0] != '\0');
    CHECK(color_eq(p.accent, dark.accent));
    CHECK(mt_palette_parse("nosuch = #112233\n", &p, err, sizeof err) == 0);
    CHECK(color_eq(p.accent, dark.accent));
    CHECK(mt_palette_parse("just words\n", &p, err, sizeof err) == 0);
    CHECK(mt_palette_parse("", &p, err, sizeof err) == 0);
    CHECK(mt_palette_parse("accent = #12345\n", &p, err, sizeof err) == 0);

    /* file load: missing -> 0 and palette stands; good -> 1;
     * bad -> -1 and palette stands */
    char palpath[512];
    snprintf(palpath, sizeof palpath, "%s/my.palette", dir);
    p = dark;
    CHECK(mt_palette_load_file(palpath, &p, err, sizeof err) == 0);
    CHECK(color_eq(p.accent, dark.accent));
    FILE *f = fopen(palpath, "w");
    CHECK(f != NULL);
    if (f) { fputs("accent = #00FF00\ncanvas = #010203\n", f); fclose(f); }
    CHECK(mt_palette_load_file(palpath, &p, err, sizeof err) == 1);
    CHECK(color_eq(p.accent, (MtColor)MT_COLOR(0, 255, 0)));
    f = fopen(palpath, "w");
    if (f) { fputs("accent = nope\n", f); fclose(f); }
    MtPalette before = p;
    CHECK(mt_palette_load_file(palpath, &p, err, sizeof err) == -1);
    CHECK(color_eq(p.accent, before.accent));

    /* watch / live reload (mtime-based, no watcher) */
    MtPaletteWatch watch;
    f = fopen(palpath, "w");
    if (f) { fputs("accent = #0000FF\n", f); fclose(f); }
    p = dark;
    CHECK(mt_palette_watch_load(&watch, palpath, &p, err, sizeof err) == 1);
    CHECK(color_eq(p.accent, (MtColor)MT_COLOR(0, 0, 255)));
    CHECK(mt_palette_maybe_reload(&watch, &p, err, sizeof err) == 0);
    /* rewrite with a different size so mtime/size both move */
    f = fopen(palpath, "w");
    if (f) { fputs("accent = #FF00FF\n# a longer comment line here\n", f); fclose(f); }
    /* mtime granularity can be 1s; force a distinct mtime */
    char cmd[600];
    snprintf(cmd, sizeof cmd, "touch -d '+2 seconds' %s", palpath);
    CHECK(system(cmd) == 0);
    CHECK(mt_palette_maybe_reload(&watch, &p, err, sizeof err) == 1);
    CHECK(color_eq(p.accent, (MtColor)MT_COLOR(255, 0, 255)));
    /* a broken edit is refused and the good palette stays */
    f = fopen(palpath, "w");
    if (f) { fputs("accent = broken!!\n", f); fclose(f); }
    snprintf(cmd, sizeof cmd, "touch -d '+4 seconds' %s", palpath);
    CHECK(system(cmd) == 0);
    CHECK(mt_palette_maybe_reload(&watch, &p, err, sizeof err) == -1);
    CHECK(color_eq(p.accent, (MtColor)MT_COLOR(255, 0, 255)));

    /* appearance + palette_file config round-trip */
    CHECK(mt_palette_save_appearance(MT_APPEARANCE_LIGHT) == 1);
    CHECK(mt_palette_load_appearance() == MT_APPEARANCE_LIGHT);
    CHECK(mt_palette_save_file(palpath) == 1);
    CHECK(mt_palette_get_file(buf, sizeof buf) == 1);
    CHECK(strcmp(buf, palpath) == 0);

    /* ---------- F-43: rebindable keys ---------- */
    MtKeyBindings kb;
    mt_keys_defaults(&kb);
    CHECK(mt_keys_find(&kb, 1, 0, 0, '1') == MT_KEYACT_VIEW_CHAT);
    CHECK(mt_keys_find(&kb, 1, 0, 0, '6') == MT_KEYACT_VIEW_SETTINGS);
    CHECK(mt_keys_find(&kb, 1, 0, 0, 0x0D) == MT_KEYACT_SEND);
    CHECK(mt_keys_find(&kb, 1, 1, 0, 0x20) == MT_KEYACT_TALK);
    CHECK(mt_keys_find(&kb, 0, 0, 0, 0x1B) == MT_KEYACT_STOP);
    CHECK(mt_keys_find(&kb, 0, 0, 0, '1') == -1); /* needs Ctrl */
    CHECK(mt_keyact_view(MT_KEYACT_VIEW_FILES) == 2);
    CHECK(mt_keyact_view(MT_KEYACT_SEND) == -1);
    mt_keys_format(&kb.b[MT_KEYACT_SEND], buf, sizeof buf);
    CHECK(strcmp(buf, "Ctrl+Enter") == 0);
    /* rebind a view key and find it at the new chord */
    CHECK(mt_keys_set(&kb, MT_KEYACT_VIEW_FILES, "Ctrl+Shift+F", err, sizeof err) == 1);
    CHECK(mt_keys_find(&kb, 1, 0, 1, 'F') == MT_KEYACT_VIEW_FILES);
    CHECK(mt_keys_find(&kb, 1, 0, 0, '3') == -1);
    /* conflict: refused, named, nothing stolen */
    MtBinding before_files = kb.b[MT_KEYACT_VIEW_FILES];
    CHECK(mt_keys_set(&kb, MT_KEYACT_VIEW_FILES, "Ctrl+1", err, sizeof err) == 0);
    CHECK(strstr(err, "Chat") != NULL);
    CHECK(mt_keys_equal(&kb.b[MT_KEYACT_VIEW_FILES], &before_files));
    CHECK(mt_keys_find(&kb, 1, 0, 0, '1') == MT_KEYACT_VIEW_CHAT);
    /* reserved + invalid refused */
    CHECK(mt_keys_set(&kb, MT_KEYACT_SEND, "Alt+F4", err, sizeof err) == 0);
    CHECK(mt_keys_set(&kb, MT_KEYACT_SEND, "Ctrl+Banana", err, sizeof err) == 0);
    /* Off disables; then the freed chord can be taken */
    CHECK(mt_keys_set(&kb, MT_KEYACT_VIEW_CHAT, "Off", err, sizeof err) == 1);
    CHECK(mt_keys_find(&kb, 1, 0, 0, '1') == -1);
    CHECK(mt_keys_set(&kb, MT_KEYACT_VIEW_FILES, "Ctrl+1", err, sizeof err) == 1);
    /* persistence round-trip + reset */
    CHECK(mt_keys_save(&kb) == 1);
    MtKeyBindings back;
    mt_keys_load(&back);
    CHECK(mt_keys_find(&back, 1, 0, 0, '1') == MT_KEYACT_VIEW_FILES);
    CHECK(mt_keys_reset(&back) == 1);
    CHECK(mt_keys_find(&back, 1, 0, 0, '1') == MT_KEYACT_VIEW_CHAT);
    MtKeyBindings back2;
    mt_keys_load(&back2);
    CHECK(mt_keys_find(&back2, 1, 0, 0, '3') == MT_KEYACT_VIEW_FILES);
    /* capture helper */
    mt_keys_spec_from_chord(1, 0, 1, 'K', buf, sizeof buf);
    CHECK(strcmp(buf, "Ctrl+Shift+K") == 0);
    mt_keys_vk_name(0x70, buf, sizeof buf);
    CHECK(strcmp(buf, "F1") == 0);

    /* ---------- U-15: account popover model ---------- */
    MtAccountPopover pop;
    memset(&pop, 0, sizeof pop);
    mt_account_connection_text(&pop, buf, sizeof buf);
    CHECK(strstr(buf, "Not connected") != NULL);
    pop.tstate = 2;
    snprintf(pop.server_name, sizeof pop.server_name, "tether-server");
    snprintf(pop.server_version, sizeof pop.server_version, "1.0");
    mt_account_connection_text(&pop, buf, sizeof buf);
    CHECK(strstr(buf, "tether-server") != NULL);
    CHECK(strstr(mt_account_update_text(MT_UPDATE_STATE_UNKNOWN), "No update check") != NULL);
    CHECK(strstr(mt_account_update_text(MT_UPDATE_STATE_BEHIND), "Update now") != NULL);
    struct MtDraw stub;
    pop.update_state = MT_UPDATE_STATE_UNKNOWN;
    float hgt = mt_account_paint((MtDraw *)&stub, &pop, 0.0f, 0.0f, 340.0f);
    CHECK(hgt > 0.0f);
    /* Check clickable when idle; Apply not (not behind) */
    CHECK(mt_account_click(&pop, pop.check_x + 4, pop.check_y + 4) == MT_ACCOUNT_CLICK_CHECK);
    CHECK(mt_account_click(&pop, pop.apply_x + 4, pop.apply_y + 4) == MT_ACCOUNT_CLICK_NONE);
    pop.update_state = MT_UPDATE_STATE_BEHIND;
    mt_account_paint((MtDraw *)&stub, &pop, 0.0f, 0.0f, 340.0f);
    CHECK(mt_account_click(&pop, pop.apply_x + 4, pop.apply_y + 4) == MT_ACCOUNT_CLICK_APPLY);
    pop.update_state = MT_UPDATE_STATE_CHECKING;
    mt_account_paint((MtDraw *)&stub, &pop, 0.0f, 0.0f, 340.0f);
    CHECK(mt_account_click(&pop, pop.check_x + 4, pop.check_y + 4) == MT_ACCOUNT_CLICK_NONE);

    /* ---------- U-13: tray menu model ---------- */
    MtTrayMenuItem items[8];
    int n = mt_tray_menu_model(0, 1, items, 8);
    CHECK(n == 4);
    CHECK(items[0].enabled == 0);
    CHECK(strstr(items[0].text, "Not connected") != NULL);
    CHECK(items[2].id == MT_TRAY_CMD_TOGGLE_WINDOW);
    CHECK(strstr(items[2].text, "Hide") != NULL);
    CHECK(items[3].id == MT_TRAY_CMD_QUIT);
    CHECK(strstr(items[3].text, "Exit") != NULL);
    n = mt_tray_menu_model(2, 0, items, 8);
    CHECK(strstr(items[0].text, "Connected") != NULL);
    CHECK(strstr(items[2].text, "Open") != NULL);
    mt_tray_tooltip(2, buf, sizeof buf);
    CHECK(strstr(buf, "connected") != NULL);
    CHECK(strncmp(buf, "Muse Tether", 11) == 0);
    mt_tray_tooltip(0, buf, sizeof buf);
    CHECK(strstr(buf, "not connected") != NULL);
    CHECK(MT_TRAY_MSG_ID_VALUE == 0x8000 + 40);

    /* ---------- App shell: tray click decision + the
     * minimize_to_tray flag parsing ---------- */
    CHECK(mt_tray_click_action(0, 0) == MT_TRAY_ACT_RESTORE);
    CHECK(mt_tray_click_action(0, 1) == MT_TRAY_ACT_RESTORE);
    CHECK(mt_tray_click_action(1, 1) == MT_TRAY_ACT_RESTORE);
    CHECK(mt_tray_click_action(1, 0) == MT_TRAY_ACT_HIDE);

    /* The gesture around the decision: a double-click arrives
     * as UP, DBLCLK, UP. Composed through the single-event
     * decision alone, the trailing UP toggled the window the
     * double-click had just restored straight back to hidden,
     * so a double-click never actually restored anything. The
     * gesture model spends the trailing UP. (States below are
     * the window state at each delivery, as main.c passes
     * them: earlier events in the gesture change later ones.) */
    {
        MtTrayGesture g = { 0 };
        /* Hidden window, double-clicked: restores, and stays. */
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 0, 0)
              == MT_TRAY_ACT_RESTORE);
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_DBLCLK, 1, 0)
              == MT_TRAY_ACT_NONE);
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 1, 0)
              == MT_TRAY_ACT_NONE);
        /* The suppression is spent: a later single click is a
         * click again. */
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 1, 0)
              == MT_TRAY_ACT_HIDE);
    }
    {
        MtTrayGesture g = { 0 };
        /* Visible window, double-clicked: the first UP hides,
         * the double-click restores, the trailing UP is spent,
         * so the gesture ends with the window restored. */
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 1, 0)
              == MT_TRAY_ACT_HIDE);
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_DBLCLK, 0, 0)
              == MT_TRAY_ACT_RESTORE);
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 1, 0)
              == MT_TRAY_ACT_NONE);
    }
    {
        MtTrayGesture g = { 0 };
        /* Minimized window, double-clicked. */
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 1, 1)
              == MT_TRAY_ACT_RESTORE);
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_DBLCLK, 1, 0)
              == MT_TRAY_ACT_NONE);
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 1, 0)
              == MT_TRAY_ACT_NONE);
        /* Two plain single clicks (no DBLCLK between) still
         * toggle twice. */
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 1, 0)
              == MT_TRAY_ACT_HIDE);
        CHECK(mt_tray_gesture_action(&g, MT_TRAY_EVENT_UP, 0, 0)
              == MT_TRAY_ACT_RESTORE);
    }
    CHECK(mt_tray_flag_on("on") == 1);
    CHECK(mt_tray_flag_on("ON") == 1);
    CHECK(mt_tray_flag_on("1") == 1);
    CHECK(mt_tray_flag_on("true") == 1);
    CHECK(mt_tray_flag_on("Yes") == 1);
    CHECK(mt_tray_flag_on("off") == 0);
    CHECK(mt_tray_flag_on("0") == 0);
    CHECK(mt_tray_flag_on("") == 0);
    CHECK(mt_tray_flag_on("banana") == 0);
    CHECK(mt_tray_flag_on(NULL) == 0);

    /* ---------- F-01: input_status view-model ---------- */
    {
        MtInputStatus st;
        MtInputIndicator ind;
        const char *live =
            "remote_input: live (mouse_move acting)\n"
            "last_tool: mouse_move\n"
            "last_action_utc: 2026-12-13T19:20:00Z\n"
            "actions: 3\n"
            "local_input_detection: available (GetLastInputInfo)\n"
            "kill_switch: clear\n";
        CHECK(mt_input_parse_status(live, &st) == 1);
        CHECK(st.state == MT_INPUT_LIVE);
        CHECK(strcmp(st.live_tool, "mouse_move") == 0);
        CHECK(strcmp(st.last_tool, "mouse_move") == 0);
        CHECK(st.actions == 3 && st.kill_engaged == 0 &&
              st.detection_available == 1);
        mt_input_indicator_model(&st, &ind);
        CHECK(ind.visible == 1 && ind.level == 2);
        CHECK(strstr(ind.text, "REMOTE INPUT LIVE") != NULL &&
              strstr(ind.text, "mouse_move") != NULL);

        const char *idle =
            "remote_input: idle\nlast_tool: none\nactions: 0\n"
            "local_input_detection: unavailable on this machine "
            "(no Windows desktop)\nkill_switch: clear\n";
        CHECK(mt_input_parse_status(idle, &st) == 1);
        CHECK(st.state == MT_INPUT_IDLE && st.last_tool[0] == '\0' &&
              st.detection_available == 0);
        mt_input_indicator_model(&st, &ind);
        CHECK(ind.visible == 0 && ind.level == 0); /* idle: absent */

        const char *yielded =
            "remote_input: yielded to local input (a fresh gated "
            "call resumes)\nlast_tool: type_text\n"
            "last_action_utc: 2026-12-13T19:21:00Z\nactions: 5\n"
            "kill_switch: clear\n";
        CHECK(mt_input_parse_status(yielded, &st) == 1);
        CHECK(st.state == MT_INPUT_YIELDED);
        mt_input_indicator_model(&st, &ind);
        CHECK(ind.visible == 1 && ind.level == 3);
        CHECK(strstr(ind.text, "YIELDED") != NULL &&
              strstr(ind.detail, "type_text") != NULL);

        /* Kill switch engaged outranks the announcement. */
        const char *stopped =
            "remote_input: idle\nlast_tool: none\nactions: 0\n"
            "kill_switch: engaged\n";
        CHECK(mt_input_parse_status(stopped, &st) == 1);
        CHECK(st.kill_engaged == 1);
        mt_input_indicator_model(&st, &ind);
        CHECK(ind.visible == 1 && ind.level == 4);
        CHECK(strstr(ind.text, "STOPPED") != NULL);

        /* Honest unknowns: nothing unparseable may claim live. */
        CHECK(mt_input_parse_status(NULL, &st) == 0 &&
              st.state == MT_INPUT_UNKNOWN);
        CHECK(mt_input_parse_status("", &st) == 0 &&
              st.state == MT_INPUT_UNKNOWN);
        CHECK(mt_input_parse_status("remote_input: live\n", &st) == 0 &&
              st.state == MT_INPUT_UNKNOWN);
        CHECK(mt_input_parse_status(
                  "remote_input: live (mouse move acting)\n", &st) == 0 &&
              st.state == MT_INPUT_UNKNOWN);
        CHECK(mt_input_parse_status(
                  "remote_input: live (mouse_move)\n", &st) == 0 &&
              st.state == MT_INPUT_UNKNOWN);
        CHECK(mt_input_parse_status(
                  "remote_input: busy\n", &st) == 0 &&
              st.state == MT_INPUT_UNKNOWN);
        CHECK(mt_input_parse_status(
                  "error: tool not found\n", &st) == 0 &&
              st.state == MT_INPUT_UNKNOWN);
        mt_input_indicator_model(&st, &ind);
        CHECK(ind.visible == 1 && ind.level == 1);
        CHECK(strstr(ind.text, "unknown") != NULL &&
              strstr(ind.text, "LIVE") == NULL);
        mt_input_indicator_model(NULL, &ind);
        CHECK(ind.level == 1);

        /* Tray: tooltip and extended menu follow the status. */
        CHECK(mt_input_parse_status(live, &st) == 1);
        mt_tray_input_tooltip(2, &st, buf, sizeof buf);
        CHECK(strstr(buf, "connected") != NULL &&
              strstr(buf, "REMOTE INPUT LIVE") != NULL &&
              strstr(buf, "mouse_move") != NULL);
        MtTrayMenuItem xi[8];
        int xn = mt_tray_menu_model_input(2, 1, &st, xi, 8);
        CHECK(xn == 6);
        CHECK(strstr(xi[1].text, "LIVE") != NULL &&
              strstr(xi[1].text, "mouse_move") != NULL);
        CHECK(xi[4].id == MT_TRAY_CMD_PANIC_STOP &&
              xi[4].enabled == 1);
        CHECK(strstr(xi[4].text, "Panic stop") != NULL);
        CHECK(xi[5].id == MT_TRAY_CMD_QUIT);
        /* Engaged: the panic item is a disabled label, not a button. */
        CHECK(mt_input_parse_status(stopped, &st) == 1);
        xn = mt_tray_menu_model_input(2, 1, &st, xi, 8);
        CHECK(xn == 6 && xi[4].enabled == 0 && xi[4].id == 0);
        CHECK(strstr(xi[1].text, "stopped") != NULL);
        /* NULL status: unknown label, panic stop still offered. */
        xn = mt_tray_menu_model_input(0, 0, NULL, xi, 8);
        CHECK(xn == 6 && strstr(xi[1].text, "unknown") != NULL &&
              xi[4].id == MT_TRAY_CMD_PANIC_STOP);
        /* The base model is unchanged for its existing callers. */
        CHECK(mt_tray_menu_model(0, 1, xi, 8) == 4);
    }

    /* ---------- Settings integration: capture + appearance --- */
    {
        MtSettingsView view;
        mt_settings_view_init(&view);
        struct MtDraw stub2;
        float need = mt_settings_paint((MtDraw *)&stub2, &view,
                                       0.0f, 0.0f, 640.0f, 400.0f);
        CHECK(need > 0.0f);
        CHECK(view.keyrow_w > 0);
        /* arm capture on the Files view row, then press Ctrl+Shift+F */
        int row = MT_KEYACT_VIEW_FILES;
        CHECK(mt_settings_click(&view, view.keyrow_x[row] + 4,
                                view.keyrow_y[row] + 4)
              == MT_SETTINGS_CLICK_KEYS);
        CHECK(view.key_capture == row);
        CHECK(mt_settings_capture_key(&view, 1, 0, 1, 'F')
              == MT_SETTINGS_CLICK_KEYS);
        CHECK(view.key_capture == -1);
        MtKeyBindings live;
        mt_keys_load(&live);
        CHECK(mt_keys_find(&live, 1, 0, 1, 'F') == MT_KEYACT_VIEW_FILES);
        /* conflict through capture: status names the holder, row stays */
        CHECK(mt_settings_click(&view, view.keyrow_x[MT_KEYACT_VIEW_JOURNAL] + 4,
                                view.keyrow_y[MT_KEYACT_VIEW_JOURNAL] + 4)
              == MT_SETTINGS_CLICK_KEYS);
        mt_settings_capture_key(&view, 1, 0, 0, '1');
        CHECK(view.key_capture == MT_KEYACT_VIEW_JOURNAL); /* still armed */
        CHECK(strstr(view.key_status, "already used") != NULL);
        /* Esc cancels capture */
        mt_settings_capture_key(&view, 0, 0, 0, 0x1B);
        CHECK(view.key_capture == -1);
        /* reset button restores defaults */
        mt_settings_paint((MtDraw *)&stub2, &view, 0.0f, 0.0f, 640.0f, 400.0f);
        CHECK(mt_settings_click(&view, view.keyreset_x + 4,
                                view.keyreset_y + 4)
              == MT_SETTINGS_CLICK_KEYS);
        mt_keys_load(&live);
        CHECK(mt_keys_find(&live, 1, 0, 0, '3') == MT_KEYACT_VIEW_FILES);
        /* appearance button: Light persists through config */
        mt_settings_paint((MtDraw *)&stub2, &view, 0.0f, 0.0f, 640.0f, 400.0f);
        CHECK(mt_settings_click(&view, view.appr_x[1] + 4, view.appr_y + 4)
              == MT_SETTINGS_CLICK_APPEARANCE);
        CHECK(mt_palette_load_appearance() == MT_APPEARANCE_LIGHT);
    }

    printf("test_surfaces: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
