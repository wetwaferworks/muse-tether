/* tray.h - Phase 4 U-13: Windows system-tray presence.
 *
 * A tray icon for the app. The icon is the compiled application
 * icon resource (app/app.ico through app/app.rc, resource id
 * MT_APP_ICON_RES_ID below), the same resource the window class
 * uses, so one asset change re-faces the whole app. Builds that
 * somehow lack the resource fall back to a runtime-drawn GDI icon
 * (an accent disc with a white link glyph), so the tray never
 * appears faceless. Its menu is the small set the feature map
 * scopes:
 *   - connection state (a disabled label; honest text, from the
 *     same state the rail shows)
 *   - Open Muse Tether / Hide window
 *   - the panic stop (with the input menu model)
 *   - Exit
 * Left-click restores a hidden or minimized window (and hides a
 * visible one); a double-click restores; right-click opens the
 * menu.
 *
 * The menu model is a pure function of the app state so it is
 * natively testable on the bench; the Shell_NotifyIcon plumbing
 * is Windows-only, behind _WIN32, and is workstation-verified.
 */
#ifndef MUSE_TETHER_TRAY_H
#define MUSE_TETHER_TRAY_H

/* The application icon's resource id. Must match the ICON line in
 * app/app.rc. The window class (app/main.c) and the tray icon
 * (below) both load the icon by this id. */
#define MT_APP_ICON_RES_ID 101

/* What a tray-icon click should do, as a pure decision of the
 * window's current state (see mt_tray_click_action). */
enum {
    MT_TRAY_ACT_NONE = 0,
    MT_TRAY_ACT_RESTORE = 1, /* show a hidden window / un-minimize */
    MT_TRAY_ACT_HIDE = 2
};

/* Decide a tray left-click from the window state: a hidden window
 * restores, a minimized (iconic) window restores, a visible window
 * hides (the tray is its home while it is away). Pure. */
int mt_tray_click_action(int window_visible, int window_iconic);

/* Tray mouse events, as Shell_NotifyIcon delivers them to the
 * window (see MT_TRAY_MESSAGE in app/main.c). */
enum {
    MT_TRAY_EVENT_UP = 0,    /* WM_LBUTTONUP */
    MT_TRAY_EVENT_DBLCLK = 1 /* WM_LBUTTONDBLCLK */
};

/* The state of one tray-click gesture. A double-click is three
 * deliveries, not one: UP, DBLCLK, UP. Read as three independent
 * clicks, the sequence defeats itself - the first UP toggles the
 * window, the DBLCLK restores it, and the trailing UP toggles it
 * straight back, so a double-click on a hidden window ended with
 * the window hidden again. The gesture model remembers that a
 * double-click is in flight so the trailing UP is spent as part
 * of the same gesture. Zero-initialize before first use. */
typedef struct {
    int suppress_up; /* a DBLCLK arrived; the UP completing the
                      * gesture is not a new click */
} MtTrayGesture;

/* Decide a tray mouse event's action. UP decides by
 * mt_tray_click_action, except the UP that completes a
 * double-click, which is MT_TRAY_ACT_NONE. DBLCLK only ever
 * restores (a hidden or iconic window) and arms the suppression
 * either way. Pure; the window state is passed per event
 * because earlier events in the gesture may have changed it. */
int mt_tray_gesture_action(MtTrayGesture *g, int event,
                           int window_visible, int window_iconic);

/* Parse a boolean config value (the minimize_to_tray key in
 * tether-app.conf): "on", "1", "true", "yes" (any case) are on;
 * anything else, including NULL and an absent key's empty string,
 * is off. Pure. */
int mt_tray_flag_on(const char *value);

/* Menu command ids (also the WM_TRAYICON menu results). */
enum {
    MT_TRAY_CMD_NONE = 0,
    MT_TRAY_CMD_TOGGLE_WINDOW = 1001,
    MT_TRAY_CMD_QUIT = 1002,
    /* Phase 4 F-01 (U-13): the panic stop. The tray is its home:
     * choosing it writes tether.stop in the data directory (the
     * kill switch, via perms_engage_kill_switch in main.c). */
    MT_TRAY_CMD_PANIC_STOP = 1003
};

/* ---------- Phase 4 F-01: the remote-input announcement ----------
 *
 * The server reports its announcement state through the read-only
 * input_status tool (server/input.c), in this exact shape:
 *   remote_input: idle | live (<tool> acting) |
 *                 yielded to local input (a fresh gated call resumes)
 *   last_tool: <name or none>
 *   last_action_utc: <timestamp>   (only when last_tool is a name)
 *   actions: <n>
 *   local_input_detection: available (GetLastInputInfo) |
 *                 unavailable on this machine (no Windows desktop)
 *   kill_switch: clear | engaged
 *
 * The view-model below is pure and bench-tested: given an
 * input_status payload, what shows. Honest state only: a payload
 * that is missing, unreachable, or not exactly in this shape
 * parses to MT_INPUT_UNKNOWN, and nothing in this module can
 * produce MT_INPUT_LIVE from anything but the server's own
 * "live (<tool> acting)" line. */
enum {
    MT_INPUT_UNKNOWN = 0, /* no trustworthy status: never "live" */
    MT_INPUT_IDLE = 1,
    MT_INPUT_LIVE = 2,
    MT_INPUT_YIELDED = 3
};

typedef struct {
    int state;              /* MT_INPUT_* */
    char live_tool[64];     /* the acting tool, LIVE only */
    char last_tool[64];     /* "" when the server said none */
    char last_action_utc[32];
    long actions;           /* -1 when the payload carried none */
    int kill_engaged;       /* 1 engaged, 0 clear, -1 not reported */
    int detection_available;/* 1 available, 0 unavailable, -1 not
                             * reported */
} MtInputStatus;

/* The window indicator's view-model: what the persistent banner
 * shows for a status.
 *   level 0: absent (IDLE only: the map's wording is a persistent
 *            indicator WHILE input acts, so idle shows nothing in
 *            the window; the tray still labels the idle state)
 *   level 1: quiet (UNKNOWN: a dim line saying the status is
 *            unknown, claiming neither live nor idle)
 *   level 2: live (LIVE: unmissable, names the acting tool)
 *   level 3: yielded (YIELDED: remote input has yielded to the
 *            local hands)
 *   level 4: stopped (kill switch engaged, whatever the state:
 *            the stop outranks the announcement) */
typedef struct {
    int visible;
    int level;
    char text[192];
    char detail[192];
} MtInputIndicator;

/* Parse an input_status result text into *out. Returns 1 when the
 * remote_input line was present and exactly recognized (out then
 * holds IDLE / LIVE / YIELDED plus every other reported field);
 * returns 0 otherwise and leaves *out at MT_INPUT_UNKNOWN with
 * empty fields, so a caller can use *out unconditionally and can
 * never be shown a live state the server did not state. Pure. */
int mt_input_parse_status(const char *input_status_text,
                          MtInputStatus *out);

/* Derive the window indicator for a status. Pure. */
void mt_input_indicator_model(const MtInputStatus *st,
                              MtInputIndicator *out);

/* The tray tooltip for a connection state plus an input status:
 * the U-13 tooltip follows the announcement, so a live remote
 * input is named in the tray even when the window is hidden. */
void mt_tray_input_tooltip(int tstate, const MtInputStatus *st,
                           char *out, unsigned long out_len);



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

/* The extended tray menu: the base menu (mt_tray_menu_model)
 * plus, after the connection label, a remote-input label naming
 * the announcement state, and the panic-stop item (enabled
 * unless the kill switch is already engaged, when its label says
 * so and it is disabled). st may be NULL (unknown). Returns the
 * item count. Pure. */
int mt_tray_menu_model_input(int tstate, int window_visible,
                             const MtInputStatus *st,
                             MtTrayMenuItem *items, int max);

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
/* Store the latest parsed input status: the tray tooltip and the
 * tray menu (mt_tray_show_menu builds from the extended model)
 * follow it. Passing NULL resets to unknown. */
void mt_tray_set_input_status(const MtInputStatus *st);
/* Show the tray menu at the cursor for hwnd. */
void mt_tray_show_menu(void *hwnd_handle, int window_visible);
#endif

#endif
