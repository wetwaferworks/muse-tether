/* palette_file.c - see palette_file.h. Platform-neutral stdio. */
#include "palette_file.h"
#include "palette.h"
#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static MtColor rgb(int r, int g, int b) { MtColor c = MT_COLOR(r, g, b); return c; }

void mt_palette_dark(MtPalette *o) {
    if (!o) return;
    o->canvas = MT_PAL_CANVAS; o->rail = MT_PAL_RAIL;
    o->surface = MT_PAL_SURFACE; o->surface_user = MT_PAL_SURFACE_USER;
    o->surface_raised = MT_PAL_SURFACE_RAISED; o->field = MT_PAL_FIELD;
    o->hover = MT_PAL_HOVER; o->border = MT_PAL_BORDER;
    o->border_focus = MT_PAL_BORDER_FOCUS; o->text = MT_PAL_TEXT;
    o->text_dim = MT_PAL_TEXT_DIM; o->text_faint = MT_PAL_TEXT_FAINT;
    o->accent = MT_PAL_ACCENT; o->accent_hover = MT_PAL_ACCENT_HOVER;
    o->on_accent = MT_PAL_ON_ACCENT; o->ok = MT_PAL_OK;
    o->warn = MT_PAL_WARN; o->bad = MT_PAL_BAD;
    o->close_hover = MT_PAL_CLOSE_HOVER; o->white = MT_PAL_WHITE;
}

void mt_palette_light(MtPalette *o) {
    if (!o) return;
    /* Our own light companion to the dark palette: pale blue-grey
     * surfaces, ink text, the same accent family. */
    o->canvas = rgb(238, 242, 246); o->rail = rgb(226, 232, 239);
    o->surface = rgb(255, 255, 255); o->surface_user = rgb(219, 232, 250);
    o->surface_raised = rgb(246, 248, 251); o->field = rgb(255, 255, 255);
    o->hover = rgb(210, 220, 232); o->border = rgb(186, 198, 212);
    o->border_focus = rgb(43, 120, 215); o->text = rgb(24, 32, 42);
    o->text_dim = rgb(88, 102, 118); o->text_faint = rgb(128, 142, 158);
    o->accent = rgb(43, 120, 215); o->accent_hover = rgb(66, 139, 228);
    o->on_accent = rgb(255, 255, 255); o->ok = rgb(46, 125, 50);
    o->warn = rgb(166, 110, 20); o->bad = rgb(188, 52, 52);
    o->close_hover = rgb(232, 17, 35); o->white = rgb(255, 255, 255);
}

void mt_palette_for_appearance(MtPalette *o, int appearance, int system_dark) {
    if (appearance == MT_APPEARANCE_LIGHT ||
        (appearance == MT_APPEARANCE_SYSTEM && !system_dark))
        mt_palette_light(o);
    else
        mt_palette_dark(o);
}

int mt_appearance_parse(const char *t) {
    if (t && strcmp(t, "light") == 0) return MT_APPEARANCE_LIGHT;
    if (t && strcmp(t, "system") == 0) return MT_APPEARANCE_SYSTEM;
    return MT_APPEARANCE_DARK;
}
const char *mt_appearance_name(int a) {
    return a == MT_APPEARANCE_LIGHT ? "light"
         : a == MT_APPEARANCE_SYSTEM ? "system" : "dark";
}

typedef struct { const char *name; size_t off; } Field;
#define F(n, m) { n, offsetof(MtPalette, m) }
static const Field k_fields[] = {
    F("canvas", canvas), F("rail", rail), F("surface", surface),
    F("surface_user", surface_user), F("surface_raised", surface_raised),
    F("field", field), F("hover", hover), F("border", border),
    F("border_focus", border_focus), F("text", text),
    F("text_dim", text_dim), F("text_faint", text_faint),
    F("accent", accent), F("accent_hover", accent_hover),
    F("on_accent", on_accent), F("ok", ok), F("warn", warn),
    F("bad", bad), F("close_hover", close_hover), F("white", white),
};

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_color(const char *v, MtColor *out) {
    while (*v == ' ' || *v == '\t') v++;
    if (*v == '#') {
        v++;
        if (strlen(v) < 6) return 0;
        int c[6];
        for (int i = 0; i < 6; i++) { c[i] = hexv(v[i]); if (c[i] < 0) return 0; }
        *out = rgb(c[0] * 16 + c[1], c[2] * 16 + c[3], c[4] * 16 + c[5]);
        return 1;
    }
    int r, g, b, n = 0;
    if (sscanf(v, "%d , %d , %d %n", &r, &g, &b, &n) < 3 &&
        sscanf(v, "%d,%d,%d %n", &r, &g, &b, &n) < 3) return 0;
    if (r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255) return 0;
    *out = rgb(r, g, b);
    return 1;
}

int mt_palette_parse(const char *text, MtPalette *out, char *err, size_t err_len) {
    if (err && err_len) err[0] = '\0';
    if (!text || !out) {
        if (err && err_len) snprintf(err, err_len, "The palette file was empty or unreadable; the previous palette is still in use.");
        return 0;
    }
    MtPalette tmp = *out;
    char line[512];
    const char *p = text;
    int lineno = 0, any = 0;
    while (*p) {
        lineno++;
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len); line[len] = '\0';
        p = eol ? eol + 1 : p + strlen(p);
        char *s = line;
        while (*s == ' ' || *s == '\t' || *s == '\r') s++;
        if (!*s || *s == '#' || *s == ';') continue;
        char *eq = strchr(s, '=');
        if (!eq) {
            if (err && err_len) snprintf(err, err_len,
                "Palette file line %d has no '='; the previous palette is still in use.", lineno);
            return 0;
        }
        *eq = '\0';
        char *name = s;
        size_t nl = strlen(name);
        while (nl && (name[nl-1] == ' ' || name[nl-1] == '\t' || name[nl-1] == '\r')) name[--nl] = '\0';
        const Field *f = NULL;
        for (size_t i = 0; i < sizeof k_fields / sizeof k_fields[0]; i++)
            if (strcmp(name, k_fields[i].name) == 0) { f = &k_fields[i]; break; }
        if (!f) {
            if (err && err_len) snprintf(err, err_len,
                "Palette file line %d names a color this app does not know ('%s'); the previous palette is still in use.", lineno, name);
            return 0;
        }
        MtColor c;
        if (!parse_color(eq + 1, &c)) {
            if (err && err_len) snprintf(err, err_len,
                "Palette file line %d has a color value that is not #RRGGBB or R,G,B; the previous palette is still in use.", lineno);
            return 0;
        }
        *(MtColor *)((char *)&tmp + f->off) = c;
        any = 1;
    }
    if (!any) {
        if (err && err_len) snprintf(err, err_len, "The palette file sets no colors; the previous palette is still in use.");
        return 0;
    }
    *out = tmp;
    return 1;
}

int mt_palette_load_file(const char *path, MtPalette *out, char *err, size_t err_len) {
    if (err && err_len) err[0] = '\0';
    if (!path || !*path || !out) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0; /* missing: built-in / current palette stands */
    char *buf = (char *)malloc(64 * 1024 + 1);
    if (!buf) { fclose(f); return 0; }
    size_t n = fread(buf, 1, 64 * 1024, f);
    fclose(f);
    buf[n] = '\0';
    int ok = mt_palette_parse(buf, out, err, err_len);
    free(buf);
    return ok ? 1 : -1;
}

static int file_stat(const char *path, long *mtime, long *size) {
    struct stat st;
    if (!path || stat(path, &st) != 0) return 0;
    if (mtime) *mtime = (long)st.st_mtime;
    if (size) *size = (long)st.st_size;
    return 1;
}

int mt_palette_watch_load(MtPaletteWatch *w, const char *path, MtPalette *out, char *err, size_t err_len) {
    if (!w) return 0;
    memset(w, 0, sizeof *w);
    if (path) snprintf(w->path, sizeof w->path, "%s", path);
    int rc = mt_palette_load_file(path, out, err, err_len);
    w->have_stat = file_stat(path, &w->mtime, &w->size);
    return rc;
}

int mt_palette_maybe_reload(MtPaletteWatch *w, MtPalette *out, char *err, size_t err_len) {
    if (err && err_len) err[0] = '\0';
    if (!w || !w->path[0]) return 0;
    long mt = 0, sz = 0;
    if (!file_stat(w->path, &mt, &sz)) {
        if (w->have_stat) { w->have_stat = 0; } /* file went away: keep palette */
        return 0;
    }
    if (w->have_stat && mt == w->mtime && sz == w->size) return 0;
    w->mtime = mt; w->size = sz; w->have_stat = 1;
    int rc = mt_palette_load_file(w->path, out, err, err_len);
    return rc == 1 ? 1 : (rc == -1 ? -1 : 0);
}

int mt_palette_load_appearance(void) {
    char buf[32];
    if (!mt_config_get("appearance", buf, sizeof buf)) return MT_APPEARANCE_DARK;
    return mt_appearance_parse(buf);
}
int mt_palette_save_appearance(int a) { return mt_config_set("appearance", mt_appearance_name(a)); }
int mt_palette_get_file(char *out, size_t n) { return mt_config_get("palette_file", out, n); }
int mt_palette_save_file(const char *path) { return mt_config_set("palette_file", path ? path : ""); }
