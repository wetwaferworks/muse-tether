/* palette_file.h - Phase 4 F-38 / U-16: palette files, appearance.
 *
 * The compiled-in palette (palette.h) stays the default and the
 * fallback. A palette file is a plain text file of our own format:
 * one "name = #RRGGBB" (or "name = R,G,B") per line, '#' comment
 * lines, names from the table in palette_file.c (canvas, rail,
 * surface, surface_user, surface_raised, field, hover, border,
 * border_focus, text, text_dim, text_faint, accent, accent_hover,
 * on_accent, ok, warn, bad, close_hover, white). Unknown names,
 * bad values, and unreadable files are refused whole: the caller's
 * current palette is kept and a plain-language reason is returned.
 * A missing file is not an error: it loads the built-in defaults.
 *
 * Appearance: "dark" (the built-in dark palette), "light" (a
 * built-in light palette, our own values), or "system" (dark or
 * light following the caller's report of the OS choice). The
 * choice persists through app/config.h keys:
 *   appearance   dark | light | system
 *   palette_file path of the palette file, or empty for built-in
 *
 * Live reload, stated honestly: there is no filesystem watcher.
 * mt_palette_maybe_reload() compares the file's modification time
 * with the last load and re-reads it when it changed; the window
 * calls it on its palette timer (about every two seconds) and the
 * Settings view offers the same reload as an explicit action. A
 * file that turns invalid mid-edit keeps the previous palette and
 * reports the reason, exactly like a bad first load.
 */
#ifndef MUSE_TETHER_PALETTE_FILE_H
#define MUSE_TETHER_PALETTE_FILE_H

#include <stddef.h>
#include "draw.h"

typedef struct {
    MtColor canvas, rail, surface, surface_user, surface_raised;
    MtColor field, hover, border, border_focus;
    MtColor text, text_dim, text_faint;
    MtColor accent, accent_hover, on_accent;
    MtColor ok, warn, bad, close_hover, white;
} MtPalette;

enum { MT_APPEARANCE_DARK = 0, MT_APPEARANCE_LIGHT = 1,
       MT_APPEARANCE_SYSTEM = 2 };

/* Built-in palettes (dark = palette.h values; light is ours). */
void mt_palette_dark(MtPalette *out);
void mt_palette_light(MtPalette *out);
/* appearance + the OS-reported dark choice -> a built-in palette. */
void mt_palette_for_appearance(MtPalette *out, int appearance,
                               int system_dark);
int mt_appearance_parse(const char *text); /* unknown -> DARK */
const char *mt_appearance_name(int appearance);

/* Parse palette text into out. Returns 1 on success. On failure
 * returns 0, fills err with plain words, and leaves *out untouched
 * (parse into a copy, commit only on success). Partial files are
 * allowed: names not mentioned keep the value already in *out, so
 * a file can override just the accent. */
int mt_palette_parse(const char *text, MtPalette *out,
                     char *err, size_t err_len);

/* Load path into out (which the caller pre-fills with the palette
 * to fall back to / partially override). Returns:
 *   1 loaded, 0 file missing (out = the pre-filled palette),
 *  -1 refused (out untouched, err says why in plain words). */
int mt_palette_load_file(const char *path, MtPalette *out,
                         char *err, size_t err_len);

/* Reload state for one watched palette file. */
typedef struct {
    char path[1024];
    long mtime;      /* stat mtime at last successful/check load */
    long size;
    int have_stat;
} MtPaletteWatch;

/* (Re)arm the watch on path and load it. Same returns as load. */
int mt_palette_watch_load(MtPaletteWatch *w, const char *path,
                          MtPalette *out, char *err, size_t err_len);
/* If the watched file changed since the last load, reload it.
 * Returns 1 when a new palette was loaded, 0 when nothing changed,
 * -1 when the changed file was refused (out untouched, err set;
 * the watch advances so the same bad file is not re-reported on
 * every tick; fixing the file changes its mtime and retries). */
int mt_palette_maybe_reload(MtPaletteWatch *w, MtPalette *out,
                            char *err, size_t err_len);

/* Config helpers (app/config.h keys appearance / palette_file). */
int mt_palette_load_appearance(void);          /* MT_APPEARANCE_* */
int mt_palette_save_appearance(int appearance);
int mt_palette_get_file(char *out, size_t out_len); /* 1 when set */
int mt_palette_save_file(const char *path);

#endif
