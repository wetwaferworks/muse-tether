/* main.c - Muse Tether app shell (Windows).
 *
 * A borderless Win32 window in pure C. All drawing goes through the
 * house draw layer (draw.h); on Windows that layer is Direct2D and
 * DirectWrite (draw_d2d.c). The look follows the reference the
 * project chose: dark slate canvas, a slim left rail, rounded
 * message cards, one accent color, generous padding. The visual
 * reference was studied, not copied; this implementation is fresh.
 *
 * Phase 1 scope: the window opens, the layout draws, and the input
 * box works (a real Windows EDIT control, so selection, paste, and
 * editing behave from day one). Messages are kept locally in this
 * window only: the tether transport is not wired into the app yet,
 * and the shell says so in its own first message rather than
 * pretending otherwise.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "draw.h"

/* ---------- palette ---------- */
static const MtColor COL_CANVAS = MT_COLOR(14, 19, 25);
static const MtColor COL_RAIL = MT_COLOR(21, 28, 38);
static const MtColor COL_CARD = MT_COLOR(24, 33, 48);
static const MtColor COL_CARD_USER = MT_COLOR(29, 44, 66);
static const MtColor COL_BORDER = MT_COLOR(38, 49, 63);
static const MtColor COL_TEXT = MT_COLOR(230, 237, 243);
static const MtColor COL_DIM = MT_COLOR(139, 152, 165);
static const MtColor COL_ACCENT = MT_COLOR(76, 154, 255);

/* ---------- layout ---------- */
#define RAIL_W 220.0f
#define TITLE_H 44.0f
#define INPUT_H 64.0f
#define PAD 16.0f
#define CARD_PAD 12.0f
#define CARD_GAP 10.0f
#define EDGE 6 /* resize border, px */

/* ---------- messages ---------- */
#define MAX_MESSAGES 256
#define MAX_MESSAGE_TEXT 1024

typedef struct {
    int from_user;
    char text[MAX_MESSAGE_TEXT];
} Message;

static Message g_messages[MAX_MESSAGES];
static int g_message_count = 0;

static void add_message(int from_user, const char *text) {
    if (g_message_count >= MAX_MESSAGES) {
        memmove(&g_messages[0], &g_messages[1],
                sizeof(Message) * (MAX_MESSAGES - 1));
        g_message_count = MAX_MESSAGES - 1;
    }
    Message *m = &g_messages[g_message_count++];
    m->from_user = from_user;
    snprintf(m->text, sizeof m->text, "%s", text ? text : "");
}

/* ---------- app state ---------- */
static HWND g_hwnd = NULL;
static HWND g_edit = NULL;
static MtDraw *g_draw = NULL;
static HBRUSH g_edit_brush = NULL;
static RECT g_btn_min = {0};
static RECT g_btn_close = {0};
static WNDPROC g_edit_proc = NULL;

static void edit_send(void) {
    int len = GetWindowTextLengthW(g_edit);
    if (len <= 0) return;
    wchar_t *wide = (wchar_t *)malloc(((size_t)len + 1) * sizeof(wchar_t));
    if (!wide) return;
    GetWindowTextW(g_edit, wide, len + 1);
    int need = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char *utf8 = (char *)malloc((size_t)need);
    if (utf8) {
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, need, NULL, NULL);
        add_message(1, utf8);
        add_message(0, "The tether transport is not wired into the app yet "
                       "(Phase 1), so this stayed local. The server already "
                       "answers over stdio on this machine; the app joins it "
                       "in the next step.");
        free(utf8);
    }
    free(wide);
    SetWindowTextW(g_edit, L"");
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static LRESULT CALLBACK edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        edit_send();
        return 0;
    }
    if (msg == WM_CHAR && wp == '\r') return 0;
    return CallWindowProcW(g_edit_proc, hwnd, msg, wp, lp);
}

static void layout_edit(void) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    float x = RAIL_W + PAD;
    float y = (float)rc.bottom - INPUT_H + 12.0f;
    float w = (float)rc.right - x - PAD;
    SetWindowPos(g_edit, NULL, (int)x + 10, (int)y + 8,
                 (int)w - 20, 24, SWP_NOZORDER);
}

static float card_height(MtDraw *d, const Message *m, float text_w) {
    float text_h = mt_measure_text(d, m->text, text_w, 14.0f, 0);
    return 16.0f + 6.0f + text_h + CARD_PAD * 2.0f;
}

static void paint(void) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    float W = (float)rc.right;
    float H = (float)rc.bottom;

    mt_draw_begin(g_draw);
    mt_draw_clear(g_draw, COL_CANVAS);

    /* Title bar */
    mt_draw_text(g_draw, "Muse Tether", PAD, 13.0f, 300.0f, 20.0f,
                 13.0f, COL_TEXT, 1);
    mt_draw_fill_rect(g_draw, 0, TITLE_H - 1.0f, W, 1.0f, COL_BORDER);
    float btn_w = 46.0f;
    g_btn_min.left = (LONG)(W - btn_w * 2);
    g_btn_min.top = 0;
    g_btn_min.right = (LONG)(W - btn_w);
    g_btn_min.bottom = (LONG)TITLE_H;
    g_btn_close.left = (LONG)(W - btn_w);
    g_btn_close.top = 0;
    g_btn_close.right = (LONG)W;
    g_btn_close.bottom = (LONG)TITLE_H;
    mt_draw_text(g_draw, "-", (float)g_btn_min.left + 18.0f, 8.0f, 20.0f, 20.0f,
                 16.0f, COL_DIM, 0);
    mt_draw_text(g_draw, "x", (float)g_btn_close.left + 18.0f, 10.0f, 20.0f, 20.0f,
                 13.0f, COL_DIM, 0);

    /* Left rail */
    mt_draw_fill_rect(g_draw, 0, TITLE_H, RAIL_W, H - TITLE_H, COL_RAIL);
    mt_draw_fill_rect(g_draw, RAIL_W - 1.0f, TITLE_H, 1.0f, H - TITLE_H, COL_BORDER);
    float ry = TITLE_H + 20.0f;
    mt_draw_text(g_draw, "MUSE", PAD, ry, RAIL_W - PAD * 2, 20.0f, 15.0f, COL_ACCENT, 1);
    ry += 22.0f;
    mt_draw_text(g_draw, "One Muse, on the other end of the tether.",
                 PAD, ry, RAIL_W - PAD * 2, 44.0f, 12.0f, COL_DIM, 0);
    ry += 56.0f;
    mt_draw_fill_rect(g_draw, PAD, ry, RAIL_W - PAD * 2, 1.0f, COL_BORDER);
    ry += 14.0f;
    mt_draw_text(g_draw, "STATUS", PAD, ry, RAIL_W - PAD * 2, 16.0f, 11.0f, COL_DIM, 1);
    ry += 20.0f;
    mt_draw_text(g_draw, "tether: not connected", PAD, ry,
                 RAIL_W - PAD * 2, 18.0f, 12.0f, COL_TEXT, 0);
    ry += 20.0f;
    mt_draw_text(g_draw, "transport joins in the next step", PAD, ry,
                 RAIL_W - PAD * 2, 18.0f, 12.0f, COL_DIM, 0);

    /* Message area, bottom-anchored like a chat */
    float area_x = RAIL_W + PAD;
    float area_w = W - area_x - PAD;
    float area_top = TITLE_H + 8.0f;
    float area_bottom = H - INPUT_H - 4.0f;
    float text_w = area_w - CARD_PAD * 2.0f;

    float total = 0.0f;
    for (int i = 0; i < g_message_count; i++)
        total += card_height(g_draw, &g_messages[i], text_w) + CARD_GAP;
    float y = area_bottom - total;
    if (y < area_top) y = area_top;

    mt_draw_clip_begin(g_draw, area_x, area_top, area_w, area_bottom - area_top);
    for (int i = 0; i < g_message_count; i++) {
        const Message *m = &g_messages[i];
        float h = card_height(g_draw, m, text_w);
        if (y + h >= area_top && y <= area_bottom) {
            mt_draw_fill_round_rect(g_draw, area_x, y, area_w, h, 10.0f,
                                    m->from_user ? COL_CARD_USER : COL_CARD);
            mt_draw_text(g_draw, m->from_user ? "You" : "Muse",
                         area_x + CARD_PAD, y + CARD_PAD, text_w, 16.0f,
                         11.0f, m->from_user ? COL_ACCENT : COL_DIM, 1);
            mt_draw_text(g_draw, m->text, area_x + CARD_PAD,
                         y + CARD_PAD + 22.0f, text_w, h, 14.0f, COL_TEXT, 0);
        }
        y += h + CARD_GAP;
    }
    mt_draw_clip_end(g_draw);

    /* Input row: a rounded shell behind the real EDIT control */
    float ix = RAIL_W + PAD;
    float iy = H - INPUT_H + 12.0f;
    float iw = W - ix - PAD;
    mt_draw_fill_round_rect(g_draw, ix, iy, iw, 40.0f, 10.0f, COL_CARD);
    mt_draw_stroke_round_rect(g_draw, ix, iy, iw, 40.0f, 10.0f, COL_BORDER, 1.0f);

    mt_draw_end(g_draw);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_draw = mt_draw_create(hwnd);
            g_edit = CreateWindowExW(0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_NOHIDESEL,
                0, 0, 100, 24, hwnd, NULL, GetModuleHandleW(NULL), NULL);
            HFONT font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            SendMessageW(g_edit, WM_SETFONT, (WPARAM)font, TRUE);
            g_edit_brush = CreateSolidBrush(RGB(24, 33, 48));
            g_edit_proc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC,
                                                     (LONG_PTR)edit_proc);
            layout_edit();
            SetFocus(g_edit);
            return 0;
        }
        case WM_SIZE:
            if (g_draw)
                mt_draw_resize(g_draw, LOWORD(lp), HIWORD(lp));
            if (g_edit) layout_edit();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            paint();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLOREDIT: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, RGB(230, 237, 243));
            SetBkColor(dc, RGB(24, 33, 48));
            return (LRESULT)g_edit_brush;
        }
        case WM_NCHITTEST: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (pt.y <= EDGE) {
                if (pt.x <= EDGE) return HTTOPLEFT;
                if (pt.x >= rc.right - EDGE) return HTTOPRIGHT;
                return HTTOP;
            }
            if (pt.y >= rc.bottom - EDGE) {
                if (pt.x <= EDGE) return HTBOTTOMLEFT;
                if (pt.x >= rc.right - EDGE) return HTBOTTOMRIGHT;
                return HTBOTTOM;
            }
            if (pt.x <= EDGE) return HTLEFT;
            if (pt.x >= rc.right - EDGE) return HTRIGHT;
            if (pt.y < (LONG)TITLE_H && pt.x < g_btn_min.left) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (PtInRect(&g_btn_close, pt)) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (PtInRect(&g_btn_min, pt)) {
                ShowWindow(hwnd, SW_MINIMIZE);
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_DESTROY:
            if (g_draw) mt_draw_destroy(g_draw);
            if (g_edit_brush) DeleteObject(g_edit_brush);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmdline, int show) {
    (void)prev;
    (void)cmdline;
    SetProcessDPIAware();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    add_message(0, "Good day. This is the Muse Tether shell: one window, "
                   "one Muse, nothing in between. The tether transport "
                   "joins this window in the next step; until then, "
                   "messages you type stay in this window only.");

    WNDCLASSW wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"MuseTetherApp";
    RegisterClassW(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int w = 980, h = 660;
    g_hwnd = CreateWindowExW(0, L"MuseTetherApp", L"Muse Tether",
        WS_POPUP | WS_SYSMENU, (sw - w) / 2, (sh - h) / 2, w, h,
        NULL, NULL, inst, NULL);
    if (!g_hwnd) return 1;

    MARGINS margins = { 1, 1, 1, 1 };
    DwmExtendFrameIntoClientArea(g_hwnd, &margins);

    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return (int)msg.wParam;
}
