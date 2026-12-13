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

/* ---------- bitmaps (additive; BUILD-OUT.md section 7) ----------
 *
 * An MtBitmap is an image decoded from a file on disk (PNG, JPEG,
 * GIF, or BMP in the Windows backend, decoded with WIC). Loading
 * never crashes: a missing file, an unreadable file, or a format
 * the decoder refuses all return NULL, and drawing or sizing a
 * NULL bitmap is a no-op / zero size.
 *
 * Sizes are in the draw layer's own units (96-DPI layout pixels,
 * the same units as every coordinate in this header): a bitmap's
 * natural size is its pixel dimensions as decoded, so images land
 * in layout pixels at 100/125/150 percent display scaling exactly
 * like every other element, because the render target is pinned
 * to 96 DPI (see draw_d2d.c). mt_draw_bitmap scales the bitmap to
 * the exact destination rectangle given; it does not preserve
 * aspect ratio itself, so callers that care compute the rectangle
 * from mt_draw_bitmap_size first.
 *
 * A bitmap is realized against the render target lazily, and is
 * re-realized if the target is recreated (device loss), so a
 * loaded bitmap stays drawable across target recreation. Call
 * mt_draw_bitmap_destroy when done; destroying NULL is a no-op. */
typedef struct MtBitmap MtBitmap;

MtBitmap *mt_draw_bitmap_load(MtDraw *d, const char *path_utf8);
void mt_draw_bitmap(MtDraw *d, MtBitmap *bmp, float x, float y, float w, float h);
void mt_draw_bitmap_size(MtBitmap *bmp, float *w, float *h);
void mt_draw_bitmap_destroy(MtBitmap *bmp);

#endif /* MUSE_TETHER_DRAW_H */
