/* tray.h - Phase 4 U-13: Windows system-tray presence.
 *
 * A tray icon for the app, drawn from our own resources: the icon
 * is generated at runtime with GDI (an accent disc with a white
 * link glyph drawn from lines), never a copied asset. Its menu
 * is the small set the feature map scopes:
 *   - connection state (a disabled label; honest text, from the
 *     same state the rail shows)
 *   - Show / Hide the window
 *   - Quit
 * Left-click toggles the window; right-click opens the menu.
 *
 * The menu model is a pure function of the app state so it is
 * natively testable on the bench; the Shell_NotifyIcon plumbing
 * is Windows-only, behind _WIN32, and is workstation-verified.
 */
#ifndef MUSE_TETHER_TRAY_H
#define MUSE_TETHER_TRAY_H

/* Menu command ids (also the WM_TRAYICON menu results). */
enum {
    MT_TRAY_CMD_NONE = 0,
    MT_TRAY_CMD_TOGGLE_WINDOW = 1001,
    MT_TRAY_CMD_QUIT = 1002
};

/* Window message the tray icon posts to (defined only on Windows;
 * the value matches WM_APP+40 by construction in tray.c). */
extern const int MT_TRAY_MSG_ID_VALUE;

typedef struct {
    int id;          /* MT_TRAY_CMD_* or 0 for labels/separators */
    int enabled;     /* labels are 0 */
    int separator;
    char text[128];
} MtTrayMenuItem;

/* Build the menu for a state: tstate 0 idle / 1 connecting /
 * 2 connected, window_visible 0/1. Returns the item count. */
int mt_tray_menu_model(int tstate, int window_visible,
                       MtTrayMenuItem *items, int max);
/* The tray tooltip text for a state ("Muse Tether - connected"
 * and friends; never claims a state the app does not hold). */
void mt_tray_tooltip(int tstate, char *out, unsigned long out_len);

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* Add the tray icon for hwnd; callbacks arrive as MT_TRAY_MESSAGE
 * (lParam = mouse message, or the menu command via WM_COMMAND-
 * style handling documented in tray.c). Returns 1 on success. */
#define MT_TRAY_MESSAGE (WM_APP + 40)
int mt_tray_add(void *hwnd_handle);
void mt_tray_remove(void);
/* Refresh the icon tooltip from the current connection state. */
void mt_tray_set_state(int tstate);
/* Show the tray menu at the cursor for hwnd. */
void mt_tray_show_menu(void *hwnd_handle, int window_visible);
#endif

#endif
