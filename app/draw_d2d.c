/* draw_d2d.c - the Windows backend for the house draw layer (draw.h),
 * built on Direct2D for shapes and DirectWrite for text. Pure C, COM
 * through the vtables, no C++ and no external libraries.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h> /* define the IID_* GUIDs in this translation unit */
#include <d2d1.h>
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
