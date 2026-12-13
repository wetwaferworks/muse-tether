/* dwrite_c.h - the slice of DirectWrite Muse Tether uses, declared
 * by hand for C.
 *
 * Why this file exists: the Windows SDK's dwrite.h only compiles as
 * C++ (its interface declarations use inheritance and static_cast),
 * so the pure-C app failed to build under MSVC even though MinGW's
 * header accepts C. The stack ruling is pure C with no C++ island,
 * so instead of moving DirectWrite into a C++ file, draw_d2d.c
 * declares exactly what it calls:
 *
 *   IDWriteFactory      CreateTextFormat, CreateTextLayout, Release
 *   IDWriteTextLayout   GetMetrics, Release
 *   DWRITE_TEXT_METRICS, the weight/style/stretch enums, and the
 *   DWriteCreateFactory entry point.
 *
 * The vtable layouts are the published interface order, read from
 * the dwrite.h interface definitions (the MinGW header, which keeps
 * the same order, was used to check every slot). Slots the app never
 * calls are declared as opaque pointers so the called slots land at
 * their true indices:
 *
 *   IDWriteFactory:     CreateTextFormat = 15, CreateTextLayout = 18
 *   IDWriteTextLayout:  GetMetrics = 60
 *
 * Only draw_d2d.c includes this header.
 */
#ifndef MUSE_TETHER_DWRITE_C_H
#define MUSE_TETHER_DWRITE_C_H

#include <windows.h>

typedef enum DWRITE_FACTORY_TYPE {
    DWRITE_FACTORY_TYPE_SHARED = 0,
    DWRITE_FACTORY_TYPE_ISOLATED = 1
} DWRITE_FACTORY_TYPE;

typedef enum DWRITE_FONT_WEIGHT {
    DWRITE_FONT_WEIGHT_NORMAL = 400,
    DWRITE_FONT_WEIGHT_SEMI_BOLD = 600
} DWRITE_FONT_WEIGHT;

typedef enum DWRITE_FONT_STYLE {
    DWRITE_FONT_STYLE_NORMAL = 0
} DWRITE_FONT_STYLE;

typedef enum DWRITE_FONT_STRETCH {
    DWRITE_FONT_STRETCH_NORMAL = 5
} DWRITE_FONT_STRETCH;

typedef struct DWRITE_TEXT_METRICS {
    FLOAT left;
    FLOAT top;
    FLOAT width;
    FLOAT widthIncludingTrailingWhitespace;
    FLOAT height;
    FLOAT layoutWidth;
    FLOAT layoutHeight;
    UINT32 maxBidiReorderingDepth;
    UINT32 lineCount;
} DWRITE_TEXT_METRICS;

typedef struct IDWriteFactory IDWriteFactory;
typedef struct IDWriteTextFormat IDWriteTextFormat; /* opaque: passed
    through between CreateTextFormat and CreateTextLayout, never
    called by the app */
typedef struct IDWriteTextLayout IDWriteTextLayout;

typedef struct IDWriteFactoryVtbl {
    /* IUnknown */
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IDWriteFactory *This,
                                                REFIID riid, void **ppvObject);
    ULONG (STDMETHODCALLTYPE *AddRef)(IDWriteFactory *This);
    ULONG (STDMETHODCALLTYPE *Release)(IDWriteFactory *This);
    /* IDWriteFactory, in published order. Uncalled slots are opaque
     * pointers; only their position matters. */
    void *GetSystemFontCollection;        /* 3 */
    void *CreateCustomFontCollection;     /* 4 */
    void *RegisterFontCollectionLoader;   /* 5 */
    void *UnregisterFontCollectionLoader; /* 6 */
    void *CreateFontFileReference;        /* 7 */
    void *CreateCustomFontFileReference;  /* 8 */
    void *CreateFontFace;                 /* 9 */
    void *CreateRenderingParams;          /* 10 */
    void *CreateMonitorRenderingParams;   /* 11 */
    void *CreateCustomRenderingParams;    /* 12 */
    void *RegisterFontFileLoader;         /* 13 */
    void *UnregisterFontFileLoader;       /* 14 */
    HRESULT (STDMETHODCALLTYPE *CreateTextFormat)(
        IDWriteFactory *This, const WCHAR *fontFamilyName,
        void *fontCollection, DWRITE_FONT_WEIGHT fontWeight,
        DWRITE_FONT_STYLE fontStyle, DWRITE_FONT_STRETCH fontStretch,
        FLOAT fontSize, const WCHAR *localeName,
        IDWriteTextFormat **textFormat);  /* 15 */
    void *CreateTypography;               /* 16 */
    void *GetGdiInterop;                  /* 17 */
    HRESULT (STDMETHODCALLTYPE *CreateTextLayout)(
        IDWriteFactory *This, const WCHAR *string, UINT32 stringLength,
        IDWriteTextFormat *textFormat, FLOAT maxWidth, FLOAT maxHeight,
        IDWriteTextLayout **textLayout);  /* 18 */
    void *CreateGdiCompatibleTextLayout;  /* 19 */
    void *CreateEllipsisTrimmingSign;     /* 20 */
    void *CreateTextAnalyzer;             /* 21 */
    void *CreateNumberSubstitution;       /* 22 */
    void *CreateGlyphRunAnalysis;         /* 23 */
} IDWriteFactoryVtbl;

struct IDWriteFactory {
    const IDWriteFactoryVtbl *lpVtbl;
};

typedef struct IDWriteTextLayoutVtbl {
    /* IUnknown */
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IDWriteTextLayout *This,
                                                REFIID riid, void **ppvObject);
    ULONG (STDMETHODCALLTYPE *AddRef)(IDWriteTextLayout *This);
    ULONG (STDMETHODCALLTYPE *Release)(IDWriteTextLayout *This);
    /* IDWriteTextLayout, in published order. Uncalled slots are
     * opaque pointers; only their position matters. */
    void *SetTextAlignment;               /* 3 */
    void *SetParagraphAlignment;          /* 4 */
    void *SetWordWrapping;                /* 5 */
    void *SetReadingDirection;            /* 6 */
    void *SetFlowDirection;               /* 7 */
    void *SetIncrementalTabStop;          /* 8 */
    void *SetTrimming;                    /* 9 */
    void *SetLineSpacing;                 /* 10 */
    void *GetTextAlignment;               /* 11 */
    void *GetParagraphAlignment;          /* 12 */
    void *GetWordWrapping;                /* 13 */
    void *GetReadingDirection;            /* 14 */
    void *GetFlowDirection;               /* 15 */
    void *GetIncrementalTabStop;          /* 16 */
    void *GetTrimming;                    /* 17 */
    void *GetLineSpacing;                 /* 18 */
    void *GetFontCollection;              /* 19 */
    void *GetFontFamilyNameLength;        /* 20 */
    void *GetFontFamilyName;              /* 21 */
    void *GetFontWeight;                  /* 22 */
    void *GetFontStyle;                   /* 23 */
    void *GetFontStretch;                 /* 24 */
    void *GetFontSize;                    /* 25 */
    void *GetLocaleNameLength;            /* 26 */
    void *GetLocaleName;                  /* 27 */
    void *SetMaxWidth;                    /* 28 */
    void *SetMaxHeight;                   /* 29 */
    void *SetFontCollection;              /* 30 */
    void *SetFontFamilyName;              /* 31 */
    void *SetFontWeight;                  /* 32 */
    void *SetFontStyle;                   /* 33 */
    void *SetFontStretch;                 /* 34 */
    void *SetFontSize;                    /* 35 */
    void *SetUnderline;                   /* 36 */
    void *SetStrikethrough;               /* 37 */
    void *SetDrawingEffect;               /* 38 */
    void *SetInlineObject;                /* 39 */
    void *SetTypography;                  /* 40 */
    void *SetLocaleName;                  /* 41 */
    void *GetMaxWidth;                    /* 42 */
    void *GetMaxHeight;                   /* 43 */
    void *GetFontCollectionAt;            /* 44 (range overload) */
    void *GetFontFamilyNameLengthAt;      /* 45 */
    void *GetFontFamilyNameAt;            /* 46 */
    void *GetFontWeightAt;                /* 47 */
    void *GetFontStyleAt;                 /* 48 */
    void *GetFontStretchAt;               /* 49 */
    void *GetFontSizeAt;                  /* 50 */
    void *GetUnderline;                   /* 51 */
    void *GetStrikethrough;               /* 52 */
    void *GetDrawingEffect;               /* 53 */
    void *GetInlineObject;                /* 54 */
    void *GetTypography;                  /* 55 */
    void *GetLocaleNameLengthAt;          /* 56 */
    void *GetLocaleNameAt;                /* 57 */
    void *Draw;                           /* 58 */
    void *GetLineMetrics;                 /* 59 */
    HRESULT (STDMETHODCALLTYPE *GetMetrics)(IDWriteTextLayout *This,
                                            DWRITE_TEXT_METRICS *textMetrics); /* 60 */
    void *GetOverhangMetrics;             /* 61 */
    void *GetClusterMetrics;              /* 62 */
    void *DetermineMinWidth;               /* 63 */
    void *HitTestPoint;                   /* 64 */
    void *HitTestTextPosition;            /* 65 */
    void *HitTestTextRange;               /* 66 */
} IDWriteTextLayoutVtbl;

struct IDWriteTextLayout {
    const IDWriteTextLayoutVtbl *lpVtbl;
};

/* The factory GUID, as published: b859ee5a-d838-4b5b-a2e8-1adc7d93db48. */
static const GUID IID_IDWriteFactory = {
    0xb859ee5a, 0xd838, 0x4b5b,
    { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 }
};

/* Exported by dwrite.dll; declared here because the SDK header that
 * normally carries it does not compile as C. */
HRESULT WINAPI DWriteCreateFactory(DWRITE_FACTORY_TYPE factoryType,
                                   REFIID iid, IUnknown **factory);

/* Call-site macros in the usual COBJMACROS shape, so the drawing
 * code reads the same as it did against the SDK header. */
#define IDWriteFactory_CreateTextFormat(This, family_name, collection, weight, style, stretch, size, locale, format) \
    (This)->lpVtbl->CreateTextFormat(This, family_name, collection, weight, style, stretch, size, locale, format)
#define IDWriteFactory_CreateTextLayout(This, string, len, format, max_width, max_height, layout) \
    (This)->lpVtbl->CreateTextLayout(This, string, len, format, max_width, max_height, layout)
#define IDWriteFactory_Release(This) \
    (This)->lpVtbl->Release(This)
#define IDWriteTextLayout_GetMetrics(This, metrics) \
    (This)->lpVtbl->GetMetrics(This, metrics)
#define IDWriteTextLayout_Release(This) \
    (This)->lpVtbl->Release(This)

#endif /* MUSE_TETHER_DWRITE_C_H */
