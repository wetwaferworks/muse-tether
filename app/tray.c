/* tray.c - see tray.h. The menu model and tooltip are platform-
 * neutral and bench-tested; the Shell_NotifyIcon plumbing and the
 * runtime-drawn icon are Windows-only. */
#include "tray.h"
#include <stdio.h>
#include <string.h>

const int MT_TRAY_MSG_ID_VALUE = 0x8000 + 40; /* WM_APP + 40 */

void mt_tray_tooltip(int tstate, char *out, unsigned long out_len) {
    if (!out || !out_len) return;
    const char *s = tstate == 2 ? "connected"
                  : tstate == 1 ? "connecting" : "not connected";
    snprintf(out, out_len, "Muse Tether - %s", s);
}

int mt_tray_menu_model(int tstate, int window_visible,
                       MtTrayMenuItem *items, int max) {
    if (!items || max <= 0) return 0;
    int n = 0;
    if (n < max) {
        MtTrayMenuItem *it = &items[n++];
        memset(it, 0, sizeof *it);
        it->id = 0; it->enabled = 0;
        if (tstate == 2) snprintf(it->text, sizeof it->text, "Connected to the tether server");
        else if (tstate == 1) snprintf(it->text, sizeof it->text, "Connecting...");
        else snprintf(it->text, sizeof it->text, "Not connected");
    }
    if (n < max) {
        MtTrayMenuItem *it = &items[n++];
        memset(it, 0, sizeof *it);
        it->separator = 1;
    }
    if (n < max) {
        MtTrayMenuItem *it = &items[n++];
        memset(it, 0, sizeof *it);
        it->id = MT_TRAY_CMD_TOGGLE_WINDOW; it->enabled = 1;
        snprintf(it->text, sizeof it->text, "%s",
                 window_visible ? "Hide window" : "Show window");
    }
    if (n < max) {
        MtTrayMenuItem *it = &items[n++];
        memset(it, 0, sizeof *it);
        it->id = MT_TRAY_CMD_QUIT; it->enabled = 1;
        snprintf(it->text, sizeof it->text, "Quit Muse Tether");
    }
    return n;
}

#ifdef _WIN32
#include <shellapi.h>

#define TRAY_ICON_ID 1
static NOTIFYICONDATAW g_nid;
static HICON g_icon = NULL;
static int g_added = 0;
static int g_tstate = 0;

/* Draw our own icon: a 32x32 accent disc with a white chain-link
 * glyph (two short diagonal strokes and two dots), drawn with GDI
 * into a bitmap pair. No asset file is involved. */
static HICON make_icon(void) {
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, 32, 32);
    HBITMAP mask = CreateBitmap(32, 32, 1, 1, NULL);
    HGDIOBJ old = SelectObject(dc, color);
    RECT rc = { 0, 0, 32, 32 };
    HBRUSH bg = CreateSolidBrush(RGB(14, 19, 25));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    HBRUSH disc = CreateSolidBrush(RGB(76, 154, 255));
    HPEN null_pen = (HPEN)GetStockObject(NULL_PEN);
    HGDIOBJ old_pen = SelectObject(dc, null_pen);
    HGDIOBJ old_brush = SelectObject(dc, disc);
    Ellipse(dc, 3, 3, 29, 29);
    SelectObject(dc, old_brush);
    DeleteObject(disc);
    HPEN white = CreatePen(PS_SOLID, 3, RGB(255, 255, 255));
    SelectObject(dc, white);
    MoveToEx(dc, 11, 21, NULL); LineTo(dc, 21, 11);
    SelectObject(dc, old_pen);
    DeleteObject(white);
    HBRUSH dot = CreateSolidBrush(RGB(255, 255, 255));
    SelectObject(dc, dot);
    Ellipse(dc, 9, 18, 15, 24);
    Ellipse(dc, 17, 8, 23, 14);
    SelectObject(dc, old_brush);
    SelectObject(dc, old);
    DeleteObject(dot);
    ReleaseDC(NULL, screen);
    DeleteDC(dc);
    ICONINFO ii;
    memset(&ii, 0, sizeof ii);
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

int mt_tray_add(void *hwnd_handle) {
    HWND hwnd = (HWND)hwnd_handle;
    if (g_added) return 1;
    if (!g_icon) g_icon = make_icon();
    memset(&g_nid, 0, sizeof g_nid);
    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = hwnd;
    g_nid.uID = TRAY_ICON_ID;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = MT_TRAY_MESSAGE;
    g_nid.hIcon = g_icon;
    mt_tray_set_state(0);
    if (!Shell_NotifyIconW(NIM_ADD, &g_nid)) return 0;
    g_added = 1;
    return 1;
}

void mt_tray_set_state(int tstate) {
    g_tstate = tstate;
    char tip[128];
    mt_tray_tooltip(tstate, tip, sizeof tip);
    wchar_t wide[128];
    MultiByteToWideChar(CP_UTF8, 0, tip, -1, wide, 128);
    wcsncpy(g_nid.szTip, wide, sizeof g_nid.szTip / sizeof(wchar_t) - 1);
    if (g_added) {
        g_nid.uFlags = NIF_TIP;
        Shell_NotifyIconW(NIM_MODIFY, &g_nid);
        g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    }
}

void mt_tray_remove(void) {
    if (g_added) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_added = 0;
    }
    if (g_icon) { DestroyIcon(g_icon); g_icon = NULL; }
}

void mt_tray_show_menu(void *hwnd_handle, int window_visible) {
    HWND hwnd = (HWND)hwnd_handle;
    /* Rebuild the menu from the model each time, so the labels
     * can never drift from the pure function the bench tests.
     * g_tstate is the state the window last set through
     * mt_tray_set_state. */
    MtTrayMenuItem items[8];
    int n = mt_tray_menu_model(g_tstate, window_visible, items, 8);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    for (int i = 0; i < n; i++) {
        if (items[i].separator) {
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        } else if (!items[i].enabled) {
            wchar_t wide[128];
            MultiByteToWideChar(CP_UTF8, 0, items[i].text, -1, wide, 128);
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, wide);
        } else {
            wchar_t wide[128];
            MultiByteToWideChar(CP_UTF8, 0, items[i].text, -1, wide, 128);
            AppendMenuW(menu, MF_STRING, (UINT_PTR)items[i].id, wide);
        }
    }
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(menu);
}
#endif /* _WIN32 */
