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
    n = mt_tray_menu_model(2, 0, items, 8);
    CHECK(strstr(items[0].text, "Connected") != NULL);
    CHECK(strstr(items[2].text, "Show") != NULL);
    mt_tray_tooltip(2, buf, sizeof buf);
    CHECK(strstr(buf, "connected") != NULL);
    mt_tray_tooltip(0, buf, sizeof buf);
    CHECK(strstr(buf, "not connected") != NULL);
    CHECK(MT_TRAY_MSG_ID_VALUE == 0x8000 + 40);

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
