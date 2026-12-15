/* tray.c - see tray.h. The menu model and tooltip are platform-
 * neutral and bench-tested; the Shell_NotifyIcon plumbing and the
 * runtime-drawn icon are Windows-only. Phase 4 F-01 extends this
 * module with the remote-input announcement: the input_status
 * parser, the window indicator's view-model, the extended tray
 * menu (input label + panic stop), and the input-aware tooltip,
 * all pure below and bench-tested in tests/test_surfaces.c. */
#include "tray.h"
#include <stdio.h>
#include <string.h>

const int MT_TRAY_MSG_ID_VALUE = 0x8000 + 40; /* WM_APP + 40 */

int mt_tray_click_action(int window_visible, int window_iconic) {
    if (!window_visible) return MT_TRAY_ACT_RESTORE;
    if (window_iconic) return MT_TRAY_ACT_RESTORE;
    return MT_TRAY_ACT_HIDE;
}

int mt_tray_gesture_action(MtTrayGesture *g, int event,
                           int window_visible, int window_iconic) {
    if (event == MT_TRAY_EVENT_DBLCLK) {
        /* A double-click only ever restores. Arm the suppression
         * whether or not this one restored: the UP that follows
         * completes this gesture and is not a new click. */
        if (g) g->suppress_up = 1;
        if (!window_visible || window_iconic)
            return MT_TRAY_ACT_RESTORE;
        return MT_TRAY_ACT_NONE;
    }
    /* MT_TRAY_EVENT_UP (and anything else): the click decision,
     * unless this UP is the second half of a double-click. */
    if (g && g->suppress_up) {
        g->suppress_up = 0;
        return MT_TRAY_ACT_NONE;
    }
    return mt_tray_click_action(window_visible, window_iconic);
}

int mt_tray_flag_on(const char *value) {
    if (!value) return 0;
    /* Case-insensitive exact match against the on-spellings; the
     * house config style is on/off (app/srvconf.c), the numeric
     * and long forms are accepted alongside. */
    static const char *const on_words[] = { "on", "1", "true", "yes" };
    for (size_t i = 0; i < sizeof on_words / sizeof on_words[0]; i++) {
        const char *a = value, *b = on_words[i];
        while (*a && *b) {
            char ca = *a, cb = *b;
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
            if (ca != cb) break;
            a++; b++;
        }
        if (*a == '\0' && *b == '\0') return 1;
    }
    return 0;
}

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
                 window_visible ? "Hide window" : "Open Muse Tether");
    }
    if (n < max) {
        MtTrayMenuItem *it = &items[n++];
        memset(it, 0, sizeof *it);
        it->id = MT_TRAY_CMD_QUIT; it->enabled = 1;
        snprintf(it->text, sizeof it->text, "Exit");
    }
    return n;
}

/* ---------- F-01: input_status parsing + indicator model ----------
 * Pure, in the perms_parse_listener_line pattern: line-anchored
 * keys, exact values, and any doubt at all is MT_INPUT_UNKNOWN. */

static void input_status_reset(MtInputStatus *out) {
    memset(out, 0, sizeof *out);
    out->state = MT_INPUT_UNKNOWN;
    out->actions = -1;
    out->kill_engaged = -1;
    out->detection_available = -1;
}

/* Copy the value of the first "<key>" line (the text after the
 * key, trimmed) into out. Returns 1 when a non-empty value was
 * found and fit whole; a value that would not fit counts as not
 * found, never as a truncated guess. */
static int input_line_value(const char *text, const char *key,
                            char *out, unsigned long out_len) {
    size_t klen = strlen(key);
    const char *p = text;
    out[0] = '\0';
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
        if (line_len > klen && memcmp(p, key, klen) == 0) {
            const char *v = p + klen;
            const char *end = p + line_len;
            while (v < end && (*v == ' ' || *v == '\t')) v++;
            while (end > v && (end[-1] == '\r' || end[-1] == ' ' ||
                               end[-1] == '\t'))
                end--;
            if (end > v) {
                size_t n = (size_t)(end - v);
                if (n >= out_len) return 0;
                memcpy(out, v, n);
                out[n] = '\0';
                return 1;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    return 0;
}

static int tool_name_valid(const char *s, size_t n) {
    if (n == 0 || n >= 64) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_'))
            return 0;
    }
    return 1;
}

int mt_input_parse_status(const char *input_status_text,
                          MtInputStatus *out) {
    if (!out) return 0;
    input_status_reset(out);
    if (!input_status_text) return 0;
    char v[256];
    if (!input_line_value(input_status_text, "remote_input:", v,
                          sizeof v))
        return 0;
    if (strcmp(v, "idle") == 0) {
        out->state = MT_INPUT_IDLE;
    } else if (strncmp(v, "live (", 6) == 0) {
        const char *tool = v + 6;
        const char *suffix = " acting)";
        size_t vlen = strlen(v), slen = strlen(suffix);
        if (vlen <= 6 + slen ||
            strcmp(v + vlen - slen, suffix) != 0 ||
            !tool_name_valid(tool, vlen - 6 - slen))
            return 0; /* not the server's exact live shape: unknown */
        out->state = MT_INPUT_LIVE;
        memcpy(out->live_tool, tool, vlen - 6 - slen);
        out->live_tool[vlen - 6 - slen] = '\0';
    } else if (strncmp(v, "yielded to local input", 22) == 0) {
        out->state = MT_INPUT_YIELDED;
    } else {
        return 0;
    }
    /* The remaining lines are reported fields, taken only in
     * their exact shapes; a malformed one is simply not reported,
     * it cannot change the state derived above. */
    char w[256];
    if (input_line_value(input_status_text, "last_tool:", w, sizeof w) &&
        strcmp(w, "none") != 0 && tool_name_valid(w, strlen(w)))
        snprintf(out->last_tool, sizeof out->last_tool, "%s", w);
    if (input_line_value(input_status_text, "last_action_utc:", w,
                         sizeof w))
        snprintf(out->last_action_utc, sizeof out->last_action_utc,
                 "%s", w);
    if (input_line_value(input_status_text, "actions:", w, sizeof w)) {
        long n = 0;
        int ok = w[0] != '\0';
        for (const char *q = w; *q && ok; q++) {
            if (*q < '0' || *q > '9') ok = 0;
            else n = n * 10 + (*q - '0');
        }
        if (ok) out->actions = n;
    }
    if (input_line_value(input_status_text, "kill_switch:", w,
                         sizeof w)) {
        if (strcmp(w, "engaged") == 0) out->kill_engaged = 1;
        else if (strcmp(w, "clear") == 0) out->kill_engaged = 0;
    }
    if (input_line_value(input_status_text,
                         "local_input_detection:", w, sizeof w)) {
        if (strncmp(w, "available", 9) == 0) out->detection_available = 1;
        else if (strncmp(w, "unavailable", 11) == 0)
            out->detection_available = 0;
    }
    return 1;
}

void mt_input_indicator_model(const MtInputStatus *st,
                              MtInputIndicator *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    MtInputStatus unknown;
    if (!st) { input_status_reset(&unknown); st = &unknown; }
    if (st->kill_engaged == 1) {
        out->visible = 1;
        out->level = 4;
        snprintf(out->text, sizeof out->text,
                 "REMOTE INPUT STOPPED - kill switch engaged");
        snprintf(out->detail, sizeof out->detail,
                 "tether.stop is present in the data directory. "
                 "Deleting it by hand is the only way to clear it.");
        return;
    }
    switch (st->state) {
        case MT_INPUT_LIVE:
            out->visible = 1;
            out->level = 2;
            snprintf(out->text, sizeof out->text,
                     "REMOTE INPUT LIVE - %s is acting on this machine",
                     st->live_tool[0] ? st->live_tool : "a tool");
            if (st->actions >= 0)
                snprintf(out->detail, sizeof out->detail,
                         "%ld remote input action(s) so far. Local "
                         "hands win: touch the mouse or keyboard and "
                         "the next call yields.", st->actions);
            else
                snprintf(out->detail, sizeof out->detail,
                         "Local hands win: touch the mouse or "
                         "keyboard and the next call yields.");
            break;
        case MT_INPUT_YIELDED:
            out->visible = 1;
            out->level = 3;
            snprintf(out->text, sizeof out->text,
                     "REMOTE INPUT YIELDED - local hands have control");
            if (st->last_tool[0])
                snprintf(out->detail, sizeof out->detail,
                         "Last remote tool: %s at %s. A fresh gated "
                         "call resumes once the local hands are "
                         "still.", st->last_tool,
                         st->last_action_utc[0] ? st->last_action_utc
                                                : "an unrecorded time");
            else
                snprintf(out->detail, sizeof out->detail,
                         "A fresh gated call resumes once the local "
                         "hands are still.");
            break;
        case MT_INPUT_IDLE:
            /* Absent, per the map's "persistent while acting"
             * wording: idle shows no window banner. The tray menu
             * label and tooltip still name the idle state. */
            out->visible = 0;
            out->level = 0;
            snprintf(out->text, sizeof out->text, "Remote input: idle");
            break;
        default: /* MT_INPUT_UNKNOWN */
            out->visible = 1;
            out->level = 1;
            snprintf(out->text, sizeof out->text,
                     "Remote input status unknown");
            snprintf(out->detail, sizeof out->detail,
                     "The server has not reported input_status, or "
                     "its answer could not be read. Input is not "
                     "claimed live, and not claimed idle.");
            break;
    }
}

void mt_tray_input_tooltip(int tstate, const MtInputStatus *st,
                           char *out, unsigned long out_len) {
    if (!out || !out_len) return;
    mt_tray_tooltip(tstate, out, out_len);
    if (!st) return;
    char suffix[96];
    suffix[0] = '\0';
    if (st->kill_engaged == 1)
        snprintf(suffix, sizeof suffix, " - kill switch engaged");
    else if (st->state == MT_INPUT_LIVE)
        snprintf(suffix, sizeof suffix, " - REMOTE INPUT LIVE (%s)",
                 st->live_tool[0] ? st->live_tool : "tool");
    else if (st->state == MT_INPUT_YIELDED)
        snprintf(suffix, sizeof suffix, " - remote input yielded");
    else if (st->state == MT_INPUT_IDLE)
        snprintf(suffix, sizeof suffix, " - remote input idle");
    else
        snprintf(suffix, sizeof suffix, " - remote input unknown");
    size_t used = strlen(out);
    if (used + 1 < (size_t)out_len)
        snprintf(out + used, (size_t)out_len - used, "%s", suffix);
}

int mt_tray_menu_model_input(int tstate, int window_visible,
                             const MtInputStatus *st,
                             MtTrayMenuItem *items, int max) {
    if (!items || max <= 0) return 0;
    MtTrayMenuItem base[8];
    int bn = mt_tray_menu_model(tstate, window_visible, base, 8);
    MtInputStatus unknown;
    if (!st) { input_status_reset(&unknown); st = &unknown; }
    int n = 0;
    /* base[0]: the connection label; the input label follows it. */
    if (bn > 0 && n < max) items[n++] = base[0];
    if (n < max) {
        MtTrayMenuItem *it = &items[n++];
        memset(it, 0, sizeof *it);
        it->id = 0; it->enabled = 0;
        if (st->kill_engaged == 1)
            snprintf(it->text, sizeof it->text,
                     "Remote input: stopped (kill switch engaged)");
        else if (st->state == MT_INPUT_LIVE)
            snprintf(it->text, sizeof it->text,
                     "Remote input LIVE: %s acting",
                     st->live_tool[0] ? st->live_tool : "a tool");
        else if (st->state == MT_INPUT_YIELDED)
            snprintf(it->text, sizeof it->text,
                     "Remote input: yielded to local input");
        else if (st->state == MT_INPUT_IDLE)
            snprintf(it->text, sizeof it->text, "Remote input: idle");
        else
            snprintf(it->text, sizeof it->text,
                     "Remote input: status unknown");
    }
    /* base[1..]: separator, toggle; then the panic stop; then the
     * rest of the base menu (quit). */
    for (int i = 1; i < bn && i < 3 && n < max; i++) items[n++] = base[i];
    if (n < max) {
        MtTrayMenuItem *it = &items[n++];
        memset(it, 0, sizeof *it);
        if (st->kill_engaged == 1) {
            it->id = 0; it->enabled = 0;
            snprintf(it->text, sizeof it->text,
                     "Kill switch already engaged (tether.stop)");
        } else {
            it->id = MT_TRAY_CMD_PANIC_STOP; it->enabled = 1;
            snprintf(it->text, sizeof it->text,
                     "Panic stop: stop remote input (tether.stop)");
        }
    }
    for (int i = 3; i < bn && n < max; i++) items[n++] = base[i];
    return n;
}

#ifdef _WIN32
#include <shellapi.h>

#define TRAY_ICON_ID 1
static NOTIFYICONDATAW g_nid;
static HICON g_icon = NULL;
static int g_added = 0;
static int g_tstate = 0;
static MtInputStatus g_input; /* F-01: last parsed input_status;
                               * zeroed = MT_INPUT_UNKNOWN */

/* Fallback icon, drawn at runtime: a 32x32 accent disc with a
 * white chain-link glyph (two short diagonal strokes and two
 * dots), drawn with GDI into a bitmap pair. The application icon
 * proper is the compiled resource (app/app.ico via app/app.rc);
 * this drawing is only the safety net for a build that somehow
 * lacks the resource, so the tray never appears faceless. */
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
    if (!g_icon) {
        /* The compiled application icon first (the same resource
         * the window class carries); the runtime drawing is the
         * fallback, never the other way round. */
        HINSTANCE inst = (HINSTANCE)GetWindowLongPtrW(hwnd,
                                                      GWLP_HINSTANCE);
        g_icon = LoadIconW(inst, MAKEINTRESOURCEW(MT_APP_ICON_RES_ID));
        if (!g_icon) g_icon = make_icon();
    }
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

void mt_tray_set_input_status(const MtInputStatus *st) {
    if (st) g_input = *st;
    else input_status_reset(&g_input);
    mt_tray_set_state(g_tstate); /* the tooltip follows the status */
}

void mt_tray_set_state(int tstate) {
    g_tstate = tstate;
    char tip[128];
    mt_tray_input_tooltip(tstate, &g_input, tip, sizeof tip);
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
    int n = mt_tray_menu_model_input(g_tstate, window_visible,
                                     &g_input, items, 8);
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
