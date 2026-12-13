/* draw.h - the Muse Tether house draw layer.
 *
 * The app talks only to this header. The Windows backend (draw_d2d.c)
 * answers these calls with Direct2D and DirectWrite. A future Linux
 * backend answers the same calls with its own platform drawing, and
 * the app code does not change: this layer is the deliberate port
 * seam between the app and the platform.
 *
 * Coordinates are in device-independent pixels (96 DPI units), origin
 * at the top-left of the window's client area. Text is UTF-8.
 */
#ifndef MUSE_TETHER_DRAW_H
#define MUSE_TETHER_DRAW_H

typedef struct {
    float r, g, b, a;
} MtColor;

#define MT_COLOR(R, G, B) \
    { (R) / 255.0f, (G) / 255.0f, (B) / 255.0f, 1.0f }
#define MT_COLORA(R, G, B, A) \
    { (R) / 255.0f, (G) / 255.0f, (B) / 255.0f, (A) / 255.0f }

typedef struct MtDraw MtDraw;

/* Create a draw context bound to a window (an HWND on Windows; the
 * caller passes it as void* so this header stays platform-neutral). */
MtDraw *mt_draw_create(void *window_handle);
void mt_draw_destroy(MtDraw *d);
void mt_draw_resize(MtDraw *d, unsigned width, unsigned height);

void mt_draw_begin(MtDraw *d);
void mt_draw_end(MtDraw *d);

/* Clip drawing to a rectangle until the matching end call. */
void mt_draw_clip_begin(MtDraw *d, float x, float y, float w, float h);
void mt_draw_clip_end(MtDraw *d);

void mt_draw_clear(MtDraw *d, MtColor color);
void mt_draw_fill_rect(MtDraw *d, float x, float y, float w, float h, MtColor color);
void mt_draw_fill_round_rect(MtDraw *d, float x, float y, float w, float h,
                             float radius, MtColor color);
void mt_draw_stroke_round_rect(MtDraw *d, float x, float y, float w, float h,
                               float radius, MtColor color, float width);
/* Draw a straight line between two points. Used for the window
 * control glyphs (minimize bar, close cross) so they stay crisp at
 * any size instead of depending on font glyphs. */
void mt_draw_line(MtDraw *d, float x1, float y1, float x2, float y2,
                  MtColor color, float width);

/* Draw text inside a box, word-wrapped, top-left aligned. font_size is
 * in the same pixel units as the coordinates. */
void mt_draw_text(MtDraw *d, const char *utf8, float x, float y, float w, float h,
                  float font_size, MtColor color, int bold);

/* Measure the height text needs when wrapped at the given width. */
float mt_measure_text(MtDraw *d, const char *utf8, float w, float font_size, int bold);

#endif /* MUSE_TETHER_DRAW_H */
