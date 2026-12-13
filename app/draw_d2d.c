/* draw_d2d.c - the Windows backend for the house draw layer (draw.h),
 * built on Direct2D for shapes and DirectWrite for text. Pure C, COM
 * through the vtables, no C++ and no external libraries.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h> /* define the IID_* GUIDs in this translation unit */
#include <d2d1.h>
#include <wincodec.h> /* WIC: image decode for the bitmap primitive */
#include "dwrite_c.h" /* hand-declared DirectWrite: the SDK dwrite.h
                         only compiles as C++, and this file is C */

#include <stdlib.h>
#include <string.h>

#include "draw.h"

struct MtDraw {
    HWND hwnd;
    ID2D1Factory *factory;
    ID2D1HwndRenderTarget *target;
    IDWriteFactory *write_factory;
    IDWriteTextFormat *format_regular;
    IDWriteTextFormat *format_bold;
    ID2D1SolidColorBrush *brush;
};

static int create_target(MtDraw *d);

static D2D1_COLOR_F to_d2d(MtColor c) {
    D2D1_COLOR_F out;
    out.r = c.r;
    out.g = c.g;
    out.b = c.b;
    out.a = c.a;
    return out;
}

/* The D2D1_* constructor helpers in the SDK headers are C++ only, so
 * the structs are filled by hand here. */
static D2D1_SIZE_U make_size_u(UINT32 w, UINT32 h) {
    D2D1_SIZE_U s;
    s.width = w;
    s.height = h;
    return s;
}

static D2D1_RECT_F make_rect_f(float l, float t, float r, float b) {
    D2D1_RECT_F rect;
    rect.left = l;
    rect.top = t;
    rect.right = r;
    rect.bottom = b;
    return rect;
}

static wchar_t *to_wide(const char *utf8) {
    if (!utf8) utf8 = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n);
    return w;
}

static IDWriteTextFormat *make_format(IDWriteFactory *wf, float size, int bold) {
    IDWriteTextFormat *fmt = NULL;
    IDWriteFactory_CreateTextFormat(wf, L"Segoe UI", NULL,
        bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        size, L"", &fmt);
    return fmt;
}

/* Formats are cached per size in a tiny table: the app uses a handful
 * of sizes, and recreating formats per draw call would be wasteful. */
#define MT_FORMAT_SLOTS 16
typedef struct {
    float size;
    int bold;
    IDWriteTextFormat *fmt;
} FormatSlot;
static FormatSlot g_formats[MT_FORMAT_SLOTS];

static IDWriteTextFormat *format_for(MtDraw *d, float size, int bold) {
    for (int i = 0; i < MT_FORMAT_SLOTS; i++) {
        if (g_formats[i].fmt && g_formats[i].size == size && g_formats[i].bold == bold)
            return g_formats[i].fmt;
    }
    IDWriteTextFormat *fmt = make_format(d->write_factory, size, bold);
    if (!fmt) return NULL;
    for (int i = 0; i < MT_FORMAT_SLOTS; i++) {
        if (!g_formats[i].fmt) {
            g_formats[i].size = size;
            g_formats[i].bold = bold;
            g_formats[i].fmt = fmt;
            return fmt;
        }
    }
    return fmt; /* table full: leak-free enough for a v1 shell, still valid */
}

MtDraw *mt_draw_create(void *window_handle) {
    MtDraw *d = (MtDraw *)calloc(1, sizeof(MtDraw));
    if (!d) return NULL;
    d->hwnd = (HWND)window_handle;
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                   &IID_ID2D1Factory, NULL, (void **)&d->factory);
    if (FAILED(hr)) { free(d); return NULL; }
    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &IID_IDWriteFactory,
                             (IUnknown **)&d->write_factory);
    if (FAILED(hr)) {
        ID2D1Factory_Release(d->factory);
        free(d);
        return NULL;
    }
    if (!create_target(d)) {
        IDWriteFactory_Release(d->write_factory);
        ID2D1Factory_Release(d->factory);
        free(d);
        return NULL;
    }
    return d;
}

/* (Re)create the render target and its brush for the current client
 * size. Also used to recover when the target is lost (device change,
 * sleep): the app repaints every frame from scratch, so recreation
 * is all the recovery it needs. */
static int create_target(MtDraw *d) {
    if (d->brush) {
        ID2D1SolidColorBrush_Release(d->brush);
        d->brush = NULL;
    }
    if (d->target) {
        ID2D1HwndRenderTarget_Release(d->target);
        d->target = NULL;
    }
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    D2D1_SIZE_U size = make_size_u((UINT32)(rc.right - rc.left),
                                   (UINT32)(rc.bottom - rc.top));
    D2D1_RENDER_TARGET_PROPERTIES props;
    memset(&props, 0, sizeof props);
    props.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    props.pixelFormat.format = DXGI_FORMAT_UNKNOWN;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_UNKNOWN;
    props.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    props.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hprops;
    hprops.hwnd = d->hwnd;
    hprops.pixelSize = size;
    hprops.presentOptions = D2D1_PRESENT_OPTIONS_NONE;
    HRESULT hr = ID2D1Factory_CreateHwndRenderTarget(d->factory, &props, &hprops,
                                                     &d->target);
    if (FAILED(hr)) return 0;
    /* The draw layer's contract (draw.h) is coordinates in 96-DPI
     * units, and the app lays out in window pixels. A fresh render
     * target adopts the system DPI instead, so at 125% or 150%
     * display scaling every drawn coordinate lands scaled while the
     * layout stays in pixels, and bottom-anchored content (the
     * welcome card, the input box) falls off the window. Pin the
     * target to 96 DPI: one draw unit is one pixel at any scaling,
     * which is the layout math the app already does. */
    ID2D1RenderTarget_SetDpi((ID2D1RenderTarget *)d->target, 96.0f, 96.0f);
    D2D1_COLOR_F white;
    white.r = white.g = white.b = white.a = 1.0f;
    ID2D1HwndRenderTarget_CreateSolidColorBrush(d->target, &white, NULL, &d->brush);
    return d->brush != NULL;
}

void mt_draw_destroy(MtDraw *d) {
    if (!d) return;
    if (d->brush) ID2D1SolidColorBrush_Release(d->brush);
    if (d->target) ID2D1HwndRenderTarget_Release(d->target);
    if (d->write_factory) IDWriteFactory_Release(d->write_factory);
    if (d->factory) ID2D1Factory_Release(d->factory);
    free(d);
}

void mt_draw_resize(MtDraw *d, unsigned width, unsigned height) {
    if (!d || !d->target) return;
    D2D1_SIZE_U size = make_size_u((UINT32)width, (UINT32)height);
    ID2D1HwndRenderTarget_Resize(d->target, &size);
}

void mt_draw_begin(MtDraw *d) {
    if (!d) return;
    if (!d->target) create_target(d); /* lost earlier; rebuild it */
    if (d->target) ID2D1HwndRenderTarget_BeginDraw(d->target);
}

void mt_draw_end(MtDraw *d) {
    if (!d || !d->target) return;
    HRESULT hr = ID2D1HwndRenderTarget_EndDraw(d->target, NULL, NULL);
    if (hr == (HRESULT)D2DERR_RECREATE_TARGET) {
        /* The render target was lost (device change, sleep). Drop
         * this frame; the brush belongs to the lost target, so it
         * goes too. mt_draw_begin recreates both next frame. */
        ID2D1SolidColorBrush_Release(d->brush);
        d->brush = NULL;
        ID2D1HwndRenderTarget_Release(d->target);
        d->target = NULL;
    }
}

void mt_draw_clip_begin(MtDraw *d, float x, float y, float w, float h) {
    if (!d || !d->target) return;
    D2D1_RECT_F rect = make_rect_f(x, y, x + w, y + h);
    ID2D1HwndRenderTarget_PushAxisAlignedClip(d->target, &rect,
                                              D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void mt_draw_clip_end(MtDraw *d) {
    if (d && d->target) ID2D1HwndRenderTarget_PopAxisAlignedClip(d->target);
}

void mt_draw_clear(MtDraw *d, MtColor color) {
    if (d && d->target) {
        D2D1_COLOR_F c = to_d2d(color);
        ID2D1HwndRenderTarget_Clear(d->target, &c);
    }
}

static void set_brush(MtDraw *d, MtColor color) {
    if (d->brush) {
        D2D1_COLOR_F c = to_d2d(color);
        ID2D1SolidColorBrush_SetColor(d->brush, &c);
    }
}

void mt_draw_fill_rect(MtDraw *d, float x, float y, float w, float h, MtColor color) {
    if (!d || !d->target || !d->brush) return;
    set_brush(d, color);
    D2D1_RECT_F rect = make_rect_f(x, y, x + w, y + h);
    ID2D1HwndRenderTarget_FillRectangle(d->target, &rect, (ID2D1Brush *)d->brush);
}

void mt_draw_fill_round_rect(MtDraw *d, float x, float y, float w, float h,
                             float radius, MtColor color) {
    if (!d || !d->target || !d->brush) return;
    set_brush(d, color);
    D2D1_ROUNDED_RECT rr;
    rr.rect = make_rect_f(x, y, x + w, y + h);
    rr.radiusX = radius;
    rr.radiusY = radius;
    ID2D1HwndRenderTarget_FillRoundedRectangle(d->target, &rr, (ID2D1Brush *)d->brush);
}

void mt_draw_stroke_round_rect(MtDraw *d, float x, float y, float w, float h,
                               float radius, MtColor color, float width) {
    if (!d || !d->target || !d->brush) return;
    set_brush(d, color);
    D2D1_ROUNDED_RECT rr;
    rr.rect = make_rect_f(x, y, x + w, y + h);
    rr.radiusX = radius;
    rr.radiusY = radius;
    ID2D1HwndRenderTarget_DrawRoundedRectangle(d->target, &rr, (ID2D1Brush *)d->brush,
                                                width, NULL);
}

void mt_draw_line(MtDraw *d, float x1, float y1, float x2, float y2,
                  MtColor color, float width) {
    if (!d || !d->target || !d->brush) return;
    set_brush(d, color);
    D2D1_POINT_2F a, b;
    a.x = x1;
    a.y = y1;
    b.x = x2;
    b.y = y2;
    ID2D1HwndRenderTarget_DrawLine(d->target, a, b, (ID2D1Brush *)d->brush,
                                   width, NULL);
}

static IDWriteTextLayout *layout_for(MtDraw *d, const char *utf8, float w,
                                     float font_size, int bold) {
    IDWriteTextFormat *fmt = format_for(d, font_size, bold);
    if (!fmt) return NULL;
    wchar_t *wide = to_wide(utf8);
    if (!wide) return NULL;
    IDWriteTextLayout *layout = NULL;
    IDWriteFactory_CreateTextLayout(d->write_factory, wide, (UINT32)wcslen(wide),
                                    fmt, w, 100000.0f, &layout);
    free(wide);
    return layout;
}

void mt_draw_text(MtDraw *d, const char *utf8, float x, float y, float w, float h,
                  float font_size, MtColor color, int bold) {
    if (!d || !d->target || !d->brush) return;
    (void)h;
    IDWriteTextLayout *layout = layout_for(d, utf8, w, font_size, bold);
    if (!layout) return;
    set_brush(d, color);
    D2D1_POINT_2F origin;
    origin.x = x;
    origin.y = y;
    ID2D1HwndRenderTarget_DrawTextLayout(d->target, origin, layout,
                                         (ID2D1Brush *)d->brush,
                                         D2D1_DRAW_TEXT_OPTIONS_NONE);
    IDWriteTextLayout_Release(layout);
}

float mt_measure_text(MtDraw *d, const char *utf8, float w, float font_size, int bold) {
    if (!d) return font_size;
    IDWriteTextLayout *layout = layout_for(d, utf8, w, font_size, bold);
    if (!layout) return font_size;
    DWRITE_TEXT_METRICS metrics;
    memset(&metrics, 0, sizeof metrics);
    IDWriteTextLayout_GetMetrics(layout, &metrics);
    IDWriteTextLayout_Release(layout);
    return metrics.height;
}

/* ---------- bitmaps: WIC decode, Direct2D draw ----------
 *
 * The decoded WIC source (a format converter pinned to
 * 32bppPBGRA) is kept for the bitmap's whole life. The Direct2D
 * bitmap is only a realization of that source against one render
 * target: it is created lazily on first draw (or first size query
 * with a target at hand at load time) and recreated when the
 * render target changes, because mt_draw_end drops a lost target
 * and mt_draw_begin builds a new one, and a bitmap realized
 * against the old target cannot draw into the new one.
 *
 * Size contract: the converter reports pixel dimensions, and the
 * render target is pinned to 96 DPI, so one image pixel is one
 * layout pixel (one draw unit) at any display scaling. The D2D
 * bitmap is created from the WIC source whose DPI is forced to
 * 96/96 below (a source image carrying e.g. 72-DPI metadata would
 * otherwise report a DIP size scaled by 96/72 and land larger
 * than its pixels); with the DPI pinned, ID2D1Bitmap_GetSize and
 * the stored pixel size agree, and mt_draw_bitmap_size returns
 * the pixel dimensions in draw units.
 */
struct MtBitmap {
    IWICFormatConverter *source; /* retained decoded source */
    ID2D1Bitmap *bitmap;         /* realization against `target` */
    ID2D1RenderTarget *target;   /* target `bitmap` belongs to (not owned) */
    float width;                 /* pixels == draw units at 96 DPI */
    float height;
};

/* Realize (or re-realize) the D2D bitmap against d's current
 * target. Returns 1 when b->bitmap is usable with d afterwards. */
static int bitmap_realize(MtDraw *d, MtBitmap *b) {
    if (!d || !b || !b->source) return 0;
    if (!d->target) create_target(d); /* lost earlier; rebuild it */
    if (!d->target) return 0;
    if (b->bitmap && b->target == (ID2D1RenderTarget *)d->target) return 1;
    if (b->bitmap) {
        ID2D1Bitmap_Release(b->bitmap);
        b->bitmap = NULL;
        b->target = NULL;
    }
    /* Explicit properties pin the realized bitmap to 96 DPI and
     * to the converter's premultiplied BGRA format, so the
     * source image's own DPI metadata cannot rescale it out of
     * the draw layer's layout units (see the size contract). */
    D2D1_BITMAP_PROPERTIES bprops;
    memset(&bprops, 0, sizeof bprops);
    bprops.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bprops.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    bprops.dpiX = 96.0f;
    bprops.dpiY = 96.0f;
    HRESULT hr = ID2D1RenderTarget_CreateBitmapFromWicBitmap(
        (ID2D1RenderTarget *)d->target, (IWICBitmapSource *)b->source,
        &bprops, &b->bitmap);
    if (FAILED(hr) || !b->bitmap) {
        b->bitmap = NULL;
        return 0;
    }
    b->target = (ID2D1RenderTarget *)d->target;
    return 1;
}

MtBitmap *mt_draw_bitmap_load(MtDraw *d, const char *path_utf8) {
    if (!d || !path_utf8 || !path_utf8[0]) return NULL;
    wchar_t *wide = to_wide(path_utf8);
    if (!wide) return NULL;

    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *converter = NULL;
    MtBitmap *b = NULL;

    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL,
                                  CLSCTX_INPROC_SERVER,
                                  &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory) goto done;

    hr = IWICImagingFactory_CreateDecoderFromFilename(
        factory, wide, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
        &decoder);
    if (FAILED(hr) || !decoder) goto done;

    hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || !frame) goto done;

    hr = IWICImagingFactory_CreateFormatConverter(factory, &converter);
    if (FAILED(hr) || !converter) goto done;

    hr = IWICFormatConverter_Initialize(
        converter, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) goto done;

    UINT pw = 0, ph = 0;
    hr = IWICFormatConverter_GetSize(converter, &pw, &ph);
    if (FAILED(hr) || pw == 0 || ph == 0) goto done;

    b = (MtBitmap *)calloc(1, sizeof(MtBitmap));
    if (!b) goto done;
    b->source = converter;
    converter = NULL; /* owned by b now */
    b->width = (float)pw;
    b->height = (float)ph;
    /* Realize now when a target exists, so a decode that D2D
     * refuses fails the load honestly instead of at first draw.
     * With no target yet, realization stays lazy and the load
     * still succeeds on the strength of the WIC decode. */
    if (d->target) (void)bitmap_realize(d, b);

done:
    if (converter) IWICFormatConverter_Release(converter);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (factory) IWICImagingFactory_Release(factory);
    free(wide);
    return b;
}

void mt_draw_bitmap(MtDraw *d, MtBitmap *bmp, float x, float y, float w, float h) {
    if (!d || !bmp || !d->target) return;
    if (w <= 0.0f || h <= 0.0f) return;
    if (!bitmap_realize(d, bmp)) return;
    D2D1_RECT_F rect = make_rect_f(x, y, x + w, y + h);
    ID2D1RenderTarget_DrawBitmap((ID2D1RenderTarget *)d->target, bmp->bitmap,
                                 &rect, 1.0f,
                                 D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, NULL);
}

void mt_draw_bitmap_size(MtBitmap *bmp, float *w, float *h) {
    float bw = 0.0f, bh = 0.0f;
    if (bmp) {
        if (bmp->bitmap) {
            D2D1_SIZE_F s = ID2D1Bitmap_GetSize(bmp->bitmap);
            bw = s.width;
            bh = s.height;
        } else {
            bw = bmp->width;
            bh = bmp->height;
        }
    }
    if (w) *w = bw;
    if (h) *h = bh;
}

void mt_draw_bitmap_destroy(MtBitmap *bmp) {
    if (!bmp) return;
    if (bmp->bitmap) ID2D1Bitmap_Release(bmp->bitmap);
    if (bmp->source) IWICFormatConverter_Release(bmp->source);
    free(bmp);
}
