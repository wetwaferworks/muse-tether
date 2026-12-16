/* main.c - Muse Tether app (Windows).
 *
 * A borderless Win32 window in pure C. All drawing goes through the
 * house draw layer (draw.h); on Windows that layer is Direct2D and
 * DirectWrite (draw_d2d.c). The look follows the reference the
 * project chose: dark slate canvas, a slim left rail, rounded
 * message cards, one accent color, generous padding. The visual
 * reference was studied, not copied; this implementation is fresh.
 *
 * Phase 1.1 scope: the window has real, visible controls (minimize,
 * maximize/restore, close, with hover states); the rail's Connect
 * button starts tether-server.exe and joins it over stdio (see
 * tether.c); the server's tools appear in the rail and run on click,
 * their results landing as cards; the Check for updates button runs
 * the developer-install self-update (see update.c). The build-out
 * adds the conversation layer (see agent.c): typed messages go to
 * the one configured agent process, its replies stream in as cards,
 * and every turn persists in the session store (see session.c).
 * When no agent is configured the window says so plainly, never a
 * pretend reply.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <objbase.h> /* CoInitializeEx, COINIT_* (MSVC needs this) */
#include <commdlg.h> /* GetOpenFileNameW (Area C attach picker) */
#include <shellapi.h> /* DragQueryFileW (clipboard file drops) */
#include <shlobj.h>  /* SHBrowseForFolderW (Server setup folder picker) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "draw.h"
#include "tether.h"
#include "../server/core.h" /* tether_data_dir (Area C sessions dir) */
#include "../server/json.h" /* StrBuf: building tool-call args (task_reply) */
#include "update.h"
#include "config.h"
#include "agent.h"
#include "remote.h"
#include "session.h"
#include "image.h"
#include "panels.h"
#include "perms.h"
#include "pairing.h" /* short-code pairing card (pairing-ease) */
#include "settings.h"
#include "voice.h"
#include "palette_file.h" /* Phase 4 F-38/U-16 */
#include "keys.h"         /* Phase 4 F-43 */
#include "account.h"      /* Phase 4 U-15 */
#include "tray.h"         /* Phase 4 U-13 */
#include "browser_panel.h" /* Phase 4 U-07 */

/* ---------- palette ----------
 * Adopted from app/palette.h (Area F, integration-f adoption
 * table): palette.h is the single source; COL_* names below are
 * aliases so existing paint code is untouched. One value changes
 * by F's design: the rail is MT_PAL_RAIL (19,25,34), refined from
 * Phase 1's (21,28,38). */
#include "palette.h"
/* Phase 4 (F-38/U-16): the COL_* aliases are now mutable and are
 * filled from the active MtPalette by apply_palette() below: the
 * built-in dark/light palette for the saved appearance, partially
 * overridden by the palette file when one is set. Before the first
 * apply they hold the dark palette, exactly as before. */
static MtColor COL_CANVAS = MT_PAL_CANVAS;
static MtColor COL_RAIL = MT_PAL_RAIL;
static MtColor COL_CARD = MT_PAL_SURFACE;
static MtColor COL_CARD_USER = MT_PAL_SURFACE_USER;
static MtColor COL_BORDER = MT_PAL_BORDER;
static MtColor COL_TEXT = MT_PAL_TEXT;
static MtColor COL_DIM = MT_PAL_TEXT_DIM;
static MtColor COL_ACCENT = MT_PAL_ACCENT;
static MtColor COL_ACCENT_HOVER = MT_PAL_ACCENT_HOVER;
static MtColor COL_BTN_HOVER = MT_PAL_HOVER;
static MtColor COL_CLOSE_HOVER = MT_PAL_CLOSE_HOVER;
static MtColor COL_WHITE = MT_PAL_WHITE;

static MtPalette g_palette;
static MtPaletteWatch g_palette_watch;
static int g_palette_file_active = 0;
static void apply_palette(void) {
    COL_CANVAS = g_palette.canvas;
    COL_RAIL = g_palette.rail;
    COL_CARD = g_palette.surface;
    COL_CARD_USER = g_palette.surface_user;
    COL_BORDER = g_palette.border;
    COL_TEXT = g_palette.text;
    COL_DIM = g_palette.text_dim;
    COL_ACCENT = g_palette.accent;
    COL_ACCENT_HOVER = g_palette.accent_hover;
    COL_BTN_HOVER = g_palette.hover;
    COL_CLOSE_HOVER = g_palette.close_hover;
    COL_WHITE = g_palette.white;
}
/* The OS light/dark choice for the "system" appearance: the
 * per-user AppsUseLightTheme value; dark when unreadable. */
static int system_is_dark(void) {
    DWORD val = 0, sz = sizeof val;
    if (RegGetValueW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &val, &sz) == ERROR_SUCCESS)
        return val == 0;
    return 1;
}
/* Recompute the active palette from config (appearance + palette
 * file). When note is set, the outcome lands in the Settings
 * view's palette line in plain words. Returns 1 when a palette
 * file was loaded, 0 for built-in, -1 when a file was refused
 * (previous palette kept). */
static int palette_reload(int note); /* defined with settings wiring */

/* ---------- layout ---------- */
#define RAIL_W 220.0f
#define TITLE_H 44.0f
#define INPUT_H 64.0f
#define PAD 16.0f
#define CARD_PAD 12.0f
#define CARD_GAP 10.0f
#define BTN_W 46.0f
#define MIC_W 100.0f /* mic button inside the input shell, left side */
#define EDGE 6 /* resize border, px */

/* ---------- messages ---------- */
#define MAX_MESSAGES 256
#define MAX_MESSAGE_TEXT 8192

#define KIND_TETHER 0 /* status and system cards */
#define KIND_USER 1
#define KIND_TOOL 2   /* a tool result, labeled with the tool's name */
#define KIND_AGENT 3  /* an assistant turn from the agent process */
#define KIND_ACTIVITY 4 /* agent stderr, dim activity lines */

typedef struct {
    int kind;
    char label[48];
    char text[MAX_MESSAGE_TEXT];
    char image[192]; /* stored image NAME (Area C), "" when none */
} Message;

static Message g_messages[MAX_MESSAGES];
static int g_message_count = 0;
static int g_agent_card = -1; /* g_messages index of the in-progress
                               * agent card, or -1 */

static void add_message(int kind, const char *label, const char *text) {
    if (g_message_count >= MAX_MESSAGES) {
        memmove(&g_messages[0], &g_messages[1],
                sizeof(Message) * (MAX_MESSAGES - 1));
        g_message_count = MAX_MESSAGES - 1;
        if (g_agent_card > 0) g_agent_card--;
        else if (g_agent_card == 0) g_agent_card = -1;
    }
    Message *m = &g_messages[g_message_count++];
    m->kind = kind;
    snprintf(m->label, sizeof m->label, "%s", label ? label : "");
    if (text && strlen(text) >= MAX_MESSAGE_TEXT) {
        size_t keep = MAX_MESSAGE_TEXT - 40;
        memcpy(m->text, text, keep);
        snprintf(m->text + keep, sizeof m->text - keep,
                 "\n... [truncated for display]");
    } else {
        snprintf(m->text, sizeof m->text, "%s", text ? text : "");
    }
    m->image[0] = '\0';
}

static void add_message_image(int kind, const char *label,
                              const char *text, const char *image_name) {
    add_message(kind, label, text);
    if (g_message_count > 0)
        snprintf(g_messages[g_message_count - 1].image,
                 sizeof g_messages[0].image, "%s",
                 image_name ? image_name : "");
}

/* ---------- app state ---------- */
static HWND g_hwnd = NULL;
static HWND g_edit = NULL;
static MtDraw *g_draw = NULL;
static HBRUSH g_edit_brush = NULL;
static WNDPROC g_edit_proc = NULL;

/* Window controls: rects are recomputed every paint. */
static RECT g_btn_min = {0};
static RECT g_btn_max = {0};
static RECT g_btn_close = {0};
static int g_hover_btn = 0; /* 0 none, 1 min, 2 max, 3 close */
static int g_maximized = 0;
static RECT g_restore_rect = {0};
static int g_mouse_tracked = 0;
/* Minimize-to-tray (app shell): the minimize_to_tray config key.
 * Off (the default) is the plain taskbar minimize. On, minimize
 * hides the window to the tray icon and g_tray_rect remembers
 * where it was, so a tray restore returns it to the same size
 * and position. Read at WM_CREATE and again after every
 * Settings save: the Settings view's toggle writes this same
 * key through the settings model, so a change applies at once,
 * not at next launch. */
static int g_minimize_to_tray = 0;
static void read_minimize_to_tray(void) {
    char mv[16];
    g_minimize_to_tray =
        mt_config_get("minimize_to_tray", mv, sizeof mv) &&
        mt_tray_flag_on(mv);
}
static RECT g_tray_rect = {0};
static int g_tray_rect_valid = 0;
/* The tray-click gesture state (tray.h): a double-click arrives
 * as UP, DBLCLK, UP, and the gesture model keeps the trailing UP
 * from toggling the window the double-click just restored. */
static MtTrayGesture g_tray_gesture;

/* Conversation state. */
static char g_session_id[64] = "";
static int g_agent_running = 0;
/* Phase 3 (CHAT-SPAN section 4): the conversation transport.
 * Local mode is behaviorally unchanged: when agent_transport is
 * not "remote", every site below calls the agent functions
 * exactly as before and no remote function is called. */
static int g_turn_remote = 0; /* the running turn's transport */
static int chat_is_remote(void) {
    char transport[16];
    return mt_config_get("agent_transport", transport,
                         sizeof transport) &&
           strcmp(transport, "remote") == 0;
}
static void chat_stop(void) {
    if (g_turn_remote) remote_stop(); else agent_stop();
}
/* Render the remote transport's current status as a Tether
 * card (integration-remote hook 9's render points). */
static void remote_render_status_card(void) {
    RemoteStatusInfo ri;
    remote_get_status_info(&ri);
    char txt[512];
    remote_status_text(ri.status, &ri, txt, sizeof txt);
    add_message(KIND_TETHER, "Tether", txt);
}
/* The remote settings as last acted on by the window, so a
 * Settings save that changes them can drive the transport
 * lifecycle (connect on switch to remote, shutdown on switch
 * to local, restart on a remote-field change). */
static MtSettings g_remote_snap;
static int g_remote_snap_valid = 0;
static void remote_snapshot_take(const MtSettings *s) {
    g_remote_snap = *s;
    g_remote_snap_valid = 1;
}
static int remote_tuple_changed(const MtSettings *s) {
    return strcmp(s->agent_transport,
                  g_remote_snap.agent_transport) != 0 ||
           strcmp(s->remote_target, g_remote_snap.remote_target) != 0 ||
           strcmp(s->remote_host, g_remote_snap.remote_host) != 0 ||
           strcmp(s->remote_port, g_remote_snap.remote_port) != 0 ||
           strcmp(s->remote_chatd_command,
                  g_remote_snap.remote_chatd_command) != 0;
}
static void settings_note_view_left(void); /* with the settings wiring */
static RECT g_stop_rect = {0};
static int g_hover_stop = 0;

/* Voice state (Area B). The mic button sits at the LEFT of the
 * input shell; the Stop button keeps the RIGHT while an agent turn
 * runs, so both stay usable at once and layout_edit reserves room
 * for each on its own side. The input box is modeled as committed
 * text plus a live preview: g_dict_committed is snapshotted from
 * the edit control when dictation starts, WM_VOICE_PARTIAL shows
 * committed + preview, WM_VOICE_FINAL folds the phrase into
 * committed. */
static RECT g_mic_rect = {0};
static int g_hover_mic = 0;

/* Views (Area D wiring): 0 Chat, 1 Sessions, 2 Files, 3 Journal,
 * 4 Activity, 5 Settings. The rail switcher is six entries
 * (integration-d's recommendation, adopted): Chat, Sessions,
 * Files, Journal, Activity, Settings on Ctrl+1..6.
 * Phase 4 (U-07) appends a seventh: 6 Browser, on Ctrl+7,
 * appended so every existing index keeps its meaning. The
 * task system appends an eighth the same way: 7 Tasks, on
 * Ctrl+8. */
static int g_view = 0;
static RECT g_view_rects[8];
static int g_hover_view = -1;
static const char *const VIEW_NAMES[8] = {
    "Chat", "Sessions", "Files", "Journal", "Activity", "Settings",
    "Browser", "Tasks"
};

/* Browser view state (Phase 4, U-07): the panel model from
 * browser_panel.c, refreshed by parsing browser_status result
 * text where tool results arrive (the machine_status listener
 * line's precedent). Never holds page content. */
static MtBrowserPanel g_browser_panel;

/* Chat card-stack scrolling (Phase 3 scroll fix). Before this the
 * stack was bottom-anchored with no offset at all: once the cards
 * grew past the message area, paint clamped the stack's top to the
 * area top and the newest cards ran off the bottom under the clip,
 * unreachable. The state is the shared PanelsScroll model
 * (panels.h): offset 0 pins the tail to the bottom, new cards
 * follow the tail only from there, and growth while scrolled up
 * shifts the offset so the reading position does not move. */
static PanelsScroll g_chat_scroll;
static float g_chat_view_h = 0.0f; /* message-area height, last paint */
static float g_chat_track_y = 0.0f, g_chat_track_h = 0.0f;
static float g_chat_thumb_y = 0.0f, g_chat_thumb_h = 0.0f;
static RECT g_chat_bar_rect = {0};
static RECT g_chat_thumb_rect = {0};
static int g_chat_bar = 0;      /* scrollbar shown at last paint */
static int g_chat_drag = 0;     /* thumb drag in progress */
static float g_chat_drag_grab = 0.0f; /* pointer's offset in thumb */
static int g_hover_chat_thumb = 0;

static void set_view(int v); /* defined with the panels wiring */
static int view_hotkey(UINT msg, WPARAM wp);
static void perm_mode_confirm(void); /* defined with the perms wiring */
/* Permissions state (Area E) lives up here because edit_send and
 * edit_proc, which sit above the perms wiring block, use it. */
#define MAX_PERM_CARDS 32
typedef struct {
    MtPermEntry entry; /* the card OWNS a copy */
    int resolved;
    char outcome[640]; /* grant pattern + what happened, one line */
    RECT once_rect, forever_rect, deny_rect;
} PermCard;
static PermCard g_perm_cards[MAX_PERM_CARDS];
static int g_perm_card_count = 0;
static MtPermEntry g_once_entry; /* the in-flight allow-once */
static char g_mode_confirm[32] = ""; /* armed mode-switch target */
static RECT g_kill_rect = {0};
static RECT g_mode_rect = {0};
static char g_perm_mode[32] = PERMS_MODE_ASK_FIRST;
static void perm_resolve(int idx, const char *outcome);
static int perms_reissue(const char *cmd, void *ctx); /* perms wiring */

/* Short-code pairing card (pairing-ease): the one pending
 * request from app/pairing.c, in the same Chat stack as the
 * permission cards. One at a time is the whole state: the
 * listener serves one client at a time, so one pairing can be
 * pending. The card owns a copy of the request, like PermCard. */
typedef struct {
    MtPairRequest entry;
    int present;
    int resolved;
    char outcome[640];
    RECT approve_rect, deny_rect;
} PairCard;
static PairCard g_pair_card;

/* Image attachments (Area C). The pending list, the Attach
 * button, the thumbnail strip above the input, and a small bitmap
 * cache shared by thumbnails and message cards. */
#define ATTACH_W 64.0f
#define STRIP_H 52.0f
static MtImages *g_images = NULL;
static RECT g_attach_rect = {0};
static int g_hover_attach = 0;
static RECT g_thumb_rects[MT_IMAGE_MAX_PENDING];
static struct {
    char path[MT_IMAGE_PATH_MAX];
    MtBitmap *bmp; /* NULL with path set: load failed, placeholder */
    int used;
} g_bmp_cache[32];
static int g_bmp_next = 0;

static void sessions_dir(char *out, size_t out_len) {
    char base[1024];
    tether_data_dir(base, sizeof base);
    snprintf(out, out_len, "%s/sessions", base);
}

static MtBitmap *cache_bitmap(const char *full_path) {
    for (int i = 0; i < 32; i++)
        if (g_bmp_cache[i].used &&
            strcmp(g_bmp_cache[i].path, full_path) == 0)
            return g_bmp_cache[i].bmp;
    int slot = g_bmp_next;
    g_bmp_next = (g_bmp_next + 1) % 32;
    if (g_bmp_cache[slot].bmp)
        mt_draw_bitmap_destroy(g_bmp_cache[slot].bmp);
    g_bmp_cache[slot].bmp = mt_draw_bitmap_load(g_draw, full_path);
    snprintf(g_bmp_cache[slot].path, sizeof g_bmp_cache[slot].path,
             "%s", full_path);
    g_bmp_cache[slot].used = 1;
    return g_bmp_cache[slot].bmp;
}

/* Display height of a card image at the given width: aspect from
 * the bitmap's natural size, capped; a fixed placeholder height
 * when the bitmap cannot load. */
static float card_image_height(const char *image_name, float width) {
    char dir[1088], full[MT_IMAGE_PATH_MAX];
    sessions_dir(dir, sizeof dir);
    snprintf(full, sizeof full, "%s/%s", dir, image_name);
    MtBitmap *bmp = cache_bitmap(full);
    if (!bmp) return 64.0f;
    float nw = 0, nh = 0;
    mt_draw_bitmap_size(bmp, &nw, &nh);
    if (nw <= 0 || nh <= 0) return 64.0f;
    float h = width * nh / nw;
    if (h > 320.0f) h = 320.0f;
    return h;
}
static char g_dict_committed[MAX_MESSAGE_TEXT] = "";
static int g_dict_have_base = 0;

/* Rail controls. */
static RECT g_connect_rect = {0};
static RECT g_update_rect = {0};
static RECT g_tool_rects[TETHER_MAX_TOOLS];
/* The TOOLS list scroll (workstation-readiness Defect 3): the
 * shared PanelsScroll model, translated for a top-anchored list
 * by panels_scroll_top_shift. The list's home is its first tool
 * (offset at max); g_rail_scroll_homed performs that homing on
 * the first layout after each connect. */
static PanelsScroll g_rail_scroll;
static int g_rail_scroll_homed = 0;
static float g_rail_tools_top = 0.0f; /* the list's clip top */
static float g_rail_tools_h = 0.0f;   /* the list's view height */
static int g_rail_bar = 0;            /* the list overflows */
static RECT g_rail_bar_rect = {0};
static RECT g_rail_thumb_rect = {0};
static float g_rail_thumb_y = 0.0f, g_rail_thumb_h = 0.0f;
static float g_rail_track_y = 0.0f, g_rail_track_h = 0.0f;
static int g_rail_drag = 0;
static float g_rail_drag_grab = 0.0f;
static int g_hover_rail_thumb = 0;
static int g_hover_connect = 0;
static int g_hover_update = 0;
static int g_hover_tool = -1;

/* Tether state: 0 not connected, 1 connecting, 2 connected. */
static int g_tstate = 0;
static unsigned g_gen = 0;
static TetherInfo g_info;
static char g_status[1024] = "not connected";
/* Phase 2 (Area G): the server's listener state, parsed from
 * machine_status result text by perms_parse_listener_line. Empty
 * when the server sent no listener line: shown as nothing, never
 * guessed (docs/integration-g.md section 4). */
static char g_listener_status[128] = "";
/* Phase 4 (F-01): the server's remote-input announcement state,
 * parsed from input_status result text by tray.c's pure parser.
 * Zeroed is MT_INPUT_UNKNOWN: the indicator claims nothing until
 * the server itself reports a state. g_input_poll_inflight marks
 * a poll-issued input_status call, whose result updates the
 * indicator and tray without landing as a chat card. */
static MtInputStatus g_input_status;
static int g_input_poll_inflight = 0;

static void input_status_set_unknown(void) {
    mt_input_parse_status("", &g_input_status);
    mt_tray_set_input_status(&g_input_status);
}

static void input_status_refresh_from(const char *text, int is_error) {
    if (is_error) {
        input_status_set_unknown();
        return;
    }
    mt_input_parse_status(text ? text : "", &g_input_status);
    mt_tray_set_input_status(&g_input_status);
}
static int g_busy = 0;        /* a tool call is in flight */
static int g_shell_armed = 0; /* next Enter in the box is a shell command */
/* The Tasks view's Reply affordance arms the box the same way:
 * the next Enter is a task_reply follow-up to this code, sent
 * through the server (and its permission gates) like any other
 * call. Escape in the box cancels. */
static int g_task_reply_armed = 0;
static char g_task_reply_code[16] = "";
static int g_updating = 0;
static int g_update_behind = 0; /* a check found an update; next
                                 * update click applies it */
static int g_update_state = MT_UPDATE_STATE_UNKNOWN; /* U-15 tracker */
/* Phase 4 (F-43): the live bindings the window dispatches from;
 * loaded at startup and after every Settings rebind/reset. */
static MtKeyBindings g_keys;
/* Phase 4 (U-15): the tether status popover. */
static MtAccountPopover g_account;
static int g_account_open = 0;
static RECT g_account_btn_rect = {0};

static void set_status(const char *text) {
    snprintf(g_status, sizeof g_status, "%s", text ? text : "");
}

static void refresh(void) {
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

/* ---------- the input box ---------- */

static void run_tool(const char *name); /* below */
static void run_tool_args(const char *name, const char *args_json);
static void on_connect_click(void);     /* below */
static void on_update_click(void);      /* below */
static void voice_toggle(void);         /* below */

static void layout_edit(void);

/* The edit control's current text as heap UTF-8 (caller frees),
 * or NULL when the box is empty or conversion fails. */
static char *get_edit_utf8(void) {
    int len = GetWindowTextLengthW(g_edit);
    if (len <= 0) return NULL;
    wchar_t *wide = (wchar_t *)malloc(((size_t)len + 1) * sizeof(wchar_t));
    if (!wide) return NULL;
    GetWindowTextW(g_edit, wide, len + 1);
    int need = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char *utf8 = NULL;
    if (need > 0) {
        utf8 = (char *)malloc((size_t)need);
        if (utf8)
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, need, NULL, NULL);
    }
    free(wide);
    return utf8;
}

static void set_edit_utf8(const char *text) {
    if (!text) text = "";
    int need = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (need <= 0) {
        SetWindowTextW(g_edit, L"");
        return;
    }
    wchar_t *wide = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!wide) return;
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, need);
    SetWindowTextW(g_edit, wide);
    /* Keep the caret at the end, where the preview grows. */
    SendMessageW(g_edit, EM_SETSEL, (WPARAM)need - 1, (LPARAM)need - 1);
    free(wide);
}

/* ---------- images (Area C): attach, paste ---------- */

static void report_attach_result(MtImageAddResult r) {
    if (r == MT_IMG_ADD_OK) {
        refresh();
    } else if (r == MT_IMG_ADD_UNSUPPORTED) {
        add_message(KIND_TETHER, "Tether",
                    "That file is not an image this app can attach "
                    "(PNG, JPEG, GIF, or BMP). Nothing was attached.");
        refresh();
    } else if (r == MT_IMG_ADD_FULL) {
        add_message(KIND_TETHER, "Tether",
                    "That is enough images for one message "
                    "(16 at most). Nothing more was attached.");
        refresh();
    } else {
        add_message(KIND_TETHER, "Tether",
                    "That file could not be read, so nothing was attached.");
        refresh();
    }
}

static void on_attach_click(void) {
    wchar_t file[1024] = L"";
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1024;
    ofn.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.gif;*.bmp\0"
                      L"All files\0*.*\0";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return; /* cancelled: no card */
    char path[MT_IMAGE_PATH_MAX];
    WideCharToMultiByte(CP_UTF8, 0, file, -1, path, sizeof path,
                        NULL, NULL);
    report_attach_result(mt_images_add(g_images, path));
}

/* Ctrl+V image paste (integration-c section 4): returns 1 when an
 * image was attached (the key is consumed), 0 to let the EDIT
 * control's own text paste proceed. */
static int try_paste_image(void) {
    if (!g_images || !OpenClipboard(g_hwnd)) return 0;
    int attached = 0;
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        HDROP drop = (HDROP)GetClipboardData(CF_HDROP);
        if (drop && DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0) > 0) {
            wchar_t wpath[1024];
            if (DragQueryFileW(drop, 0, wpath, 1024) > 0) {
                char path[MT_IMAGE_PATH_MAX];
                WideCharToMultiByte(CP_UTF8, 0, wpath, -1, path,
                                    sizeof path, NULL, NULL);
                attached =
                    mt_images_add(g_images, path) == MT_IMG_ADD_OK;
            }
        }
    }
    if (!attached) {
        UINT png_fmt = RegisterClipboardFormatW(L"PNG");
        HANDLE h = png_fmt ? GetClipboardData(png_fmt) : NULL;
        if (h) {
            void *data = GlobalLock(h);
            SIZE_T len = GlobalSize(h);
            if (data && len > 0) {
                char dir[1024];
                tether_data_dir(dir, sizeof dir);
                attached = mt_images_add_clipboard_bytes(
                               g_images, (const unsigned char *)data,
                               (size_t)len, dir) == MT_IMG_ADD_OK;
            }
            if (data) GlobalUnlock(h);
        }
    }
    if (!attached && IsClipboardFormatAvailable(CF_DIB)) {
        HANDLE h = GetClipboardData(CF_DIB);
        if (h) {
            unsigned char *dib = (unsigned char *)GlobalLock(h);
            SIZE_T dib_len = GlobalSize(h);
            if (dib && dib_len > 0) {
                DWORD header_size = *(const DWORD *)dib;
                DWORD colors = 0;
                if (header_size >= 40) {
                    const BITMAPINFOHEADER *bih =
                        (const BITMAPINFOHEADER *)dib;
                    colors = bih->biClrUsed;
                    if (colors == 0 && bih->biBitCount <= 8)
                        colors = 1u << bih->biBitCount;
                }
                DWORD offbits = 14 + header_size + colors * 4 +
                    (header_size >= 40 &&
                     ((const BITMAPINFOHEADER *)dib)->biCompression ==
                         BI_BITFIELDS ? 12 : 0);
                size_t total = 14 + (size_t)dib_len;
                unsigned char *bmp =
                    (unsigned char *)malloc(total);
                if (bmp) {
                    BITMAPFILEHEADER *bfh =
                        (BITMAPFILEHEADER *)bmp;
                    bfh->bfType = 0x4D42;
                    bfh->bfSize = (DWORD)total;
                    bfh->bfReserved1 = 0;
                    bfh->bfReserved2 = 0;
                    bfh->bfOffBits = offbits;
                    memcpy(bmp + 14, dib, (size_t)dib_len);
                    char dir[1024];
                    tether_data_dir(dir, sizeof dir);
                    attached = mt_images_add_clipboard_bytes(
                                   g_images, bmp, total,
                                   dir) == MT_IMG_ADD_OK;
                    free(bmp);
                }
            }
            if (dib) GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (attached) refresh();
    return attached;
}

static void edit_send(void) {
    int len = GetWindowTextLengthW(g_edit);
    if (len <= 0) return;
    /* Sending is the user's own move to the tail: resume following
     * it, wherever they had scrolled to read. */
    panels_scroll_to_bottom(&g_chat_scroll);
    wchar_t *wide = (wchar_t *)malloc(((size_t)len + 1) * sizeof(wchar_t));
    if (!wide) return;
    GetWindowTextW(g_edit, wide, len + 1);
    int need = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char *utf8 = (char *)malloc((size_t)need);
    if (utf8) {
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, need, NULL, NULL);
        if (g_task_reply_armed) {
            g_task_reply_armed = 0;
            ShowWindow(g_edit, SW_HIDE);
            char label[64];
            snprintf(label, sizeof label, "You (task_reply %s)",
                     g_task_reply_code);
            add_message(KIND_USER, label, utf8);
            StrBuf ab;
            sb_init(&ab);
            sb_puts(&ab, "{\"code\":");
            sb_put_json_string(&ab, g_task_reply_code);
            sb_puts(&ab, ",\"text\":");
            sb_put_json_string(&ab, utf8);
            sb_putc(&ab, '}');
            if (ab.buf && tether_call("task_reply", ab.buf) == 0) {
                g_busy = 1;
            } else {
                add_message(KIND_TETHER, "Tether",
                            "That reply was not sent: the tether is "
                            "not connected, or another call is still "
                            "running.");
            }
            sb_free(&ab);
        } else if (g_shell_armed) {
            g_shell_armed = 0;
            add_message(KIND_USER, "You (shell_exec)", utf8);
            if (tether_call_shell(utf8) == 0) {
                g_busy = 1;
            } else {
                add_message(KIND_TETHER, "Tether",
                            "That command was not sent: the tether is not "
                            "connected, or another call is still running.");
            }
        } else {
            /* Area C: store pending attachments beside the
             * session first, so the card, the session record, and
             * the agent carriage all reference what exists. */
            MtImageStored stored[MT_IMAGE_MAX_PENDING];
            int stored_count = 0;
            int pending = g_images ? mt_images_count(g_images) : 0;
            int store_ok = 1;
            if (pending > 0) {
                char dir[1088];
                sessions_dir(dir, sizeof dir);
                char base[256];
                snprintf(base, sizeof base, "%s", g_session_id);
                size_t bl = strlen(base);
                if (bl > 6 && strcmp(base + bl - 6, ".jsonl") == 0)
                    base[bl - 6] = '\0';
                store_ok = mt_images_store(g_images, dir, base, stored,
                                           MT_IMAGE_MAX_PENDING,
                                           &stored_count);
            }
            add_message_image(KIND_USER, "You", utf8,
                              stored_count ? stored[0].name : "");
            /* The user turn persists at send time (BUILD-OUT
             * section 4): a crash mid-turn loses nothing written. */
            mt_session_append(g_session_id, "user", "You", utf8,
                              stored_count ? stored[0].name : "");
            const char *paths[MT_IMAGE_MAX_PENDING];
            for (int i = 0; i < stored_count; i++)
                paths[i] = stored[i].full_path;
            int remote = chat_is_remote();
            int rc = remote
                ? remote_start(g_hwnd, utf8,
                               stored_count ? paths : NULL,
                               stored_count)
                : agent_start(g_hwnd, utf8,
                              stored_count ? paths : NULL,
                              stored_count);
            if (rc == AGENT_OK) g_turn_remote = remote;
            if (pending > 0 && stored_count == 0) {
                add_message(KIND_TETHER, "Tether",
                            "Those images could not be stored beside "
                            "the session, so they are still attached "
                            "above the input and were not sent with "
                            "the message.");
            } else if (pending > 0 && !remote) {
                char cmd[1024], args[1024];
                int configured =
                    mt_config_get("agent_command", cmd, sizeof cmd) &&
                    cmd[0] != '\0';
                if (!mt_config_get("agent_args", args, sizeof args))
                    args[0] = '\0';
                MtImageCarriage mode =
                    mt_image_carriage_mode(args, configured);
                char note[768];
                if (store_ok && stored_count == pending)
                    snprintf(note, sizeof note, "%s",
                             mt_image_carriage_note(mode));
                else
                    snprintf(note, sizeof note,
                             "%s Only %d of %d images could be "
                             "stored.", mt_image_carriage_note(mode),
                             stored_count, pending);
                add_message(KIND_TETHER, "Tether", note);
                if (rc != AGENT_BAD_ARGS) mt_images_clear(g_images);
            } else if (pending > 0 && remote &&
                       rc != AGENT_BAD_ARGS) {
                /* Remote carriage is inline on the wire (CHAT-SPAN
                 * 3.6); there is no local carriage note. */
                mt_images_clear(g_images);
            }
            if (rc == AGENT_NOT_CONFIGURED) {
                char txt[512];
                if (remote)
                    remote_not_configured_text(txt, sizeof txt);
                else
                    agent_not_configured_text(txt, sizeof txt);
                add_message(KIND_TETHER, "Tether", txt);
                mt_session_append(g_session_id, "tether", "Tether",
                                  txt, "");
            } else if (rc == REMOTE_UNREACHABLE ||
                       rc == REMOTE_AUTH_REFUSED) {
                char txt[512];
                remote_not_configured_text(txt, sizeof txt);
                add_message(KIND_TETHER, "Tether", txt);
                mt_session_append(g_session_id, "tether", "Tether",
                                  txt, "");
            } else if (rc == AGENT_BAD_ARGS && remote &&
                       utf8 && utf8[0]) {
                /* The turn's images exceed the wire caps (3.6);
                 * the message was not sent. */
                const char *txt =
                    "Those images are too large to send to the "
                    "remote endpoint (4 MB per image, 8 MB per "
                    "message), so the message was not sent. The "
                    "images are still stored beside the session.";
                add_message(KIND_TETHER, "Tether", txt);
                mt_session_append(g_session_id, "tether", "Tether",
                                  txt, "");
            } else if (rc == AGENT_BUSY) {
                add_message(KIND_TETHER, "Tether",
                            "An agent reply is still running; Stop "
                            "ends it.");
            } else if (rc == AGENT_OK) {
                g_agent_running = 1;
                add_message(KIND_AGENT, "Muse", "");
                g_agent_card = g_message_count - 1;
                layout_edit();
            } else {
                add_message(KIND_TETHER, "Tether",
                            "That message could not be sent to the "
                            "agent process.");
            }
        }
        free(utf8);
    }
    free(wide);
    SetWindowTextW(g_edit, L"");
    refresh();
}

/* Ctrl+Alt+Space toggles dictation. With Alt held the press can
 * arrive as WM_SYSKEYDOWN rather than WM_KEYDOWN. */
static int chord_action(UINT msg, WPARAM wp) {
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return -1;
    return mt_keys_find(&g_keys,
                        (GetKeyState(VK_CONTROL) & 0x8000) != 0,
                        (GetKeyState(VK_MENU) & 0x8000) != 0,
                        (GetKeyState(VK_SHIFT) & 0x8000) != 0,
                        (int)wp);
}

static int voice_hotkey(UINT msg, WPARAM wp) {
    return chord_action(msg, wp) == MT_KEYACT_TALK;
}

/* Phase 4 (F-43): a rebound Stop chord (anything but the shipped
 * Esc, whose existing handlers below keep their richer cancel
 * chain). Returns 1 when the chord is the Stop binding and it is
 * not plain Esc. */
static int stop_hotkey(UINT msg, WPARAM wp) {
    if (wp == VK_ESCAPE) return 0;
    return chord_action(msg, wp) == MT_KEYACT_STOP;
}

/* Chat scroll keys, shared by the window and the edit control
 * (whoever has focus gets the key first, exactly like view_hotkey).
 * The edit control is single-line, so Up/Down have no caret job to
 * steal; PageUp/PageDown scroll a page, the arrows one notch. */
static int chat_scroll_key(WPARAM wp) {
    if (g_view != 0) return 0;
    switch (wp) {
        case VK_PRIOR: panels_scroll_page(&g_chat_scroll, 1, g_chat_view_h); break;
        case VK_NEXT: panels_scroll_page(&g_chat_scroll, -1, g_chat_view_h); break;
        case VK_UP: panels_scroll_by(&g_chat_scroll, 54.0f, g_chat_view_h); break;
        case VK_DOWN: panels_scroll_by(&g_chat_scroll, -54.0f, g_chat_view_h); break;
        default: return 0;
    }
    refresh();
    return 1;
}

/* Rail wheel (Defect 3): the pointer decides. A wheel turn over
 * the TOOLS list scrolls the list (when it overflows); anywhere
 * else the caller's existing per-view handling stands. Shared by
 * the window proc and the edit subclass, because the wheel goes
 * to the focused window and in Chat that is usually the edit
 * control, wherever the pointer rests. WM_MOUSEWHEEL points are
 * screen coordinates. Returns 1 when consumed. */
static int rail_wheel(WPARAM wp, LPARAM lp) {
    if (!g_rail_bar) return 0;
    POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
    ScreenToClient(g_hwnd, &pt);
    if (pt.x < 0 || pt.x >= (LONG)RAIL_W) return 0;
    if (pt.y < (LONG)g_rail_tools_top ||
        pt.y >= (LONG)(g_rail_tools_top + g_rail_tools_h))
        return 0;
    float steps = (float)GET_WHEEL_DELTA_WPARAM(wp) /
                  (float)WHEEL_DELTA;
    panels_scroll_wheel_steps(&g_rail_scroll, steps, g_rail_tools_h);
    refresh();
    return 1;
}

static LRESULT CALLBACK edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && chord_action(msg, wp) == MT_KEYACT_SEND) {
        edit_send();
        return 0;
    }
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && stop_hotkey(msg, wp)) {
        if (g_shell_armed) {
            g_shell_armed = 0;
            add_message(KIND_TETHER, "Tether", "Shell command cancelled.");
            refresh();
        } else if (g_agent_running) {
            chat_stop();
        }
        return 0;
    }
    if (view_hotkey(msg, wp)) return 0;
    if (msg == WM_KEYDOWN && chat_scroll_key(wp)) return 0;
    if (msg == WM_MOUSEWHEEL) {
        /* Over the rail, the wheel scrolls the tools list, not
         * the chat (Defect 3). */
        if (rail_wheel(wp, lp)) return 0;
        /* The wheel goes to the focused window, and in Chat view
         * that is this edit control; the parent window's own
         * WM_MOUSEWHEEL only fires when the window itself has
         * focus. Both paths land on the same scroll state. */
        float steps = (float)GET_WHEEL_DELTA_WPARAM(wp) /
                      (float)WHEEL_DELTA;
        panels_scroll_wheel_steps(&g_chat_scroll, steps, g_chat_view_h);
        refresh();
        return 0;
    }
    if (voice_hotkey(msg, wp)) {
        voice_toggle();
        return 0;
    }
    if ((msg == WM_CHAR || msg == WM_SYSCHAR) && wp == ' ' &&
        (GetKeyState(VK_CONTROL) & 0x8000) &&
        (GetKeyState(VK_MENU) & 0x8000))
        return 0; /* the hotkey's character must not reach the box */
    if (msg == WM_KEYDOWN && wp == 'V' &&
        (GetKeyState(VK_CONTROL) & 0x8000)) {
        if (try_paste_image()) return 0; /* an image was attached */
        /* no image on the clipboard: fall through to text paste */
    }
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        if (g_mode_confirm[0]) {
            perm_mode_confirm();
            return 0;
        }
        edit_send();
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_mode_confirm[0]) {
        g_mode_confirm[0] = '\0';
        add_message(KIND_TETHER, "Tether",
                    "Permission mode switch cancelled; tether.conf "
                    "is unchanged.");
        refresh();
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_task_reply_armed) {
        g_task_reply_armed = 0;
        ShowWindow(g_edit, SW_HIDE);
        add_message(KIND_TETHER, "Tether", "Task reply cancelled.");
        refresh();
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_shell_armed) {
        g_shell_armed = 0;
        add_message(KIND_TETHER, "Tether", "Shell command cancelled.");
        refresh();
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_agent_running) {
        chat_stop();
        return 0;
    }
    if (msg == WM_CHAR && wp == '\r') return 0;
    return CallWindowProcW(g_edit_proc, hwnd, msg, wp, lp);
}

static void layout_edit(void) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    float x = RAIL_W + PAD + ATTACH_W + 8.0f;
    float y = (float)rc.bottom - INPUT_H + 12.0f;
    float w = (float)rc.right - x - PAD;
    /* While an agent turn runs, the Stop button sits at the right
     * of the input shell; the edit control gives it room. The mic
     * button sits at the left of the shell at all times; the edit
     * control gives it room too, so the two never collide. */
    if (g_agent_running) w -= 84.0f;
    SetWindowPos(g_edit, NULL, (int)x + 10 + (int)MIC_W + 6, (int)y + 8,
                 (int)w - 20 - (int)MIC_W - 6, 24, SWP_NOZORDER);
}

/* ---------- panels wiring (Area D) ---------- */

static void set_view(int v) {
    if (v == g_view) { refresh(); return; }
    if (g_view == 5 && v != 5) settings_note_view_left();
    /* An armed task reply belongs to the Tasks view; leaving
     * the view disarms it, so a later Enter in Chat can never
     * send one by surprise. */
    if (v != 7 && g_task_reply_armed) g_task_reply_armed = 0;
    g_view = v;
    if (v == 7) {
        panels_set_view(PANELS_VIEW_TASKS);
        ShowWindow(g_edit, SW_HIDE);
    } else if (v == 6) {
        /* Browser view: hide the input shell and ask the server
         * for a fresh browser_status (its result refreshes the
         * panel where results arrive). One call at a time, like
         * every tool path here. */
        ShowWindow(g_edit, SW_HIDE);
        if (g_tstate == 2 && !g_busy &&
            tether_call("browser_status", "{}") == 0)
            g_busy = 1;
    } else if (v >= 1 && v <= 4) {
        static const PanelsView map[5] = {
            PANELS_VIEW_SESSIONS, PANELS_VIEW_SESSIONS,
            PANELS_VIEW_FILES, PANELS_VIEW_JOURNAL,
            PANELS_VIEW_ACTIVITY
        };
        panels_set_view(map[v]);
        ShowWindow(g_edit, SW_HIDE);
    } else if (v == 5) {
        ShowWindow(g_edit, SW_HIDE);
    } else {
        ShowWindow(g_edit, SW_SHOW);
        layout_edit();
    }
    refresh();
}

/* Make `id` the live session: swap the id, clear the message
 * list, and replay its turns (the WM_CREATE load, reused). */
static void load_session_into_view(const char *id) {
    snprintf(g_session_id, sizeof g_session_id, "%s", id);
    g_message_count = 0;
    g_agent_card = -1;
    panels_scroll_init(&g_chat_scroll); /* a loaded session opens
                                          * at its tail */
    MtSessionTurn *turns = NULL;
    int n = 0;
    if (mt_session_load(g_session_id, &turns, &n)) {
        for (int i = 0; i < n; i++) {
            MtSessionTurn *t = &turns[i];
            int kind = KIND_TETHER;
            if (strcmp(t->role, "user") == 0) kind = KIND_USER;
            else if (strcmp(t->role, "assistant") == 0) kind = KIND_AGENT;
            else if (strcmp(t->role, "tool") == 0) kind = KIND_TOOL;
            add_message_image(kind, t->label, t->text, t->image);
        }
        mt_session_free(turns, n);
    }
}

static void handle_panels_action(const PanelsAction *act) {
    if (act->kind == PANELS_ACTION_NEW_SESSION) {
        if (g_agent_running) {
            set_view(0);
            add_message(KIND_TETHER, "Tether",
                        "An agent reply is still running; Stop ends "
                        "it before a new session can start.");
            refresh();
            return;
        }
        char id[64];
        if (mt_session_create(id, sizeof id)) {
            mt_config_set("active_session", id);
            load_session_into_view(id);
            set_view(0);
            add_message(KIND_TETHER, "Tether",
                        "New session started. Earlier sessions are "
                        "under Sessions in the rail.");
            refresh();
        }
    } else if (act->kind == PANELS_ACTION_LOAD_SESSION) {
        if (g_agent_running) {
            set_view(0);
            add_message(KIND_TETHER, "Tether",
                        "An agent reply is still running; Stop ends "
                        "it before another session can load.");
            refresh();
            return;
        }
        mt_config_set("active_session", act->session_id);
        load_session_into_view(act->session_id);
        set_view(0);
    } else if (act->kind == PANELS_ACTION_TASK_REPLY) {
        if (g_tstate != 2) {
            add_message(KIND_TETHER, "Tether",
                        "A task reply is sent through the tether "
                        "server, so connect first. The task itself "
                        "is saved on disk and keeps its thread "
                        "either way.");
            refresh();
            return;
        }
        snprintf(g_task_reply_code, sizeof g_task_reply_code, "%s",
                 act->task_code);
        g_task_reply_armed = 1;
        char msg[320];
        snprintf(msg, sizeof msg,
                 "Type the follow-up for %s in the box below and "
                 "press Enter. It is sent with task_reply, under "
                 "the server's permission model, and lands on the "
                 "task's thread under its code. Escape in the box "
                 "cancels.", g_task_reply_code);
        add_message(KIND_TETHER, "Tether", msg);
        ShowWindow(g_edit, SW_SHOW);
        layout_edit();
        SetFocus(g_edit);
        refresh();
    }
}

/* Ctrl+1..6 view switching, shared by the window and the edit
 * control (whoever has focus gets the key first). The digit is
 * resolved through Area F's normative shortcut table, so the list
 * Settings displays and the list the window obeys cannot drift. */
static int view_hotkey(UINT msg, WPARAM wp) {
    if (msg != WM_KEYDOWN) return 0;
    int action = chord_action(msg, wp);
    int view = mt_keyact_view(action);
    if (view >= 0) {
        set_view(view);
        return 1;
    }
    return 0;
}

/* ---------- permissions wiring (Area E) ---------- */

#define IDT_PERMS_POLL 1

static int perms_reissue(const char *cmd, void *ctx) {
    (void)ctx;
    return tether_call_shell(cmd); /* 0 = in flight */
}

static void sync_perm_cards(void) {
    int n = perms_pending_count();
    for (int i = 0; i < n; i++) {
        const MtPermEntry *e = perms_pending_at(i);
        if (!e) continue;
        int known = 0;
        for (int j = 0; j < g_perm_card_count; j++)
            if (strcmp(g_perm_cards[j].entry.key, e->key) == 0) {
                known = 1;
                break;
            }
        if (known) continue;
        if (g_perm_card_count >= MAX_PERM_CARDS) {
            /* Make room for a live request by dropping the
             * oldest resolved card. Without this, a long
             * session's answered cards fill the fixed array
             * and a new refusal gets a rail badge count but no
             * card and no buttons at all: a request the owner
             * cannot answer, with nothing on screen saying
             * why (the stale-card swallow the Dec 14 Allow
             * investigation went looking for). Resolved state
             * itself is not lost: it lives in
             * perms-resolved.txt, not in the card. */
            int drop = -1;
            for (int j = 0; j < g_perm_card_count; j++)
                if (g_perm_cards[j].resolved) { drop = j; break; }
            if (drop < 0) continue;
            memmove(&g_perm_cards[drop], &g_perm_cards[drop + 1],
                    sizeof(PermCard) *
                        (size_t)(g_perm_card_count - drop - 1));
            g_perm_card_count--;
        }
        PermCard *c = &g_perm_cards[g_perm_card_count++];
        c->entry = *e;
        c->resolved = 0;
        c->outcome[0] = '\0';
        memset(&c->once_rect, 0, sizeof(RECT));
        memset(&c->forever_rect, 0, sizeof(RECT));
        memset(&c->deny_rect, 0, sizeof(RECT));
    }
}

static float perm_card_height(MtDraw *d, const PermCard *c,
                              float text_w) {
    char text[PERMS_PROMPT_BUF];
    perms_format_prompt(&c->entry, text, sizeof text);
    float th = mt_measure_text(d, text, text_w, 13.5f, 0);
    float h = CARD_PAD + 16.0f + 6.0f + th + 8.0f + CARD_PAD;
    h += c->resolved ? 18.0f : 30.0f;
    return h;
}

static void perm_resolve(int idx, const char *outcome) {
    if (idx < 0 || idx >= g_perm_card_count) return;
    g_perm_cards[idx].resolved = 1;
    snprintf(g_perm_cards[idx].outcome,
             sizeof g_perm_cards[idx].outcome, "%s", outcome);
}

static void perm_allow_once(int idx) {
    MtPermEntry entry = g_perm_cards[idx].entry; /* copy: actions
                                                  * may re-sort */
    char why[256];
    if (!perms_command_grantable(entry.command, why, sizeof why)) {
        add_message(KIND_TETHER, "Tether", why);
        refresh();
        return;
    }
    if (strcmp(entry.origin, "stdio") != 0 ||
        strcmp(entry.tool_class, "shell_exec") != 0) {
        /* Phase 2 (Area G): the new tool classes, and any
         * tailnet-origin call. The app did not originate these and
         * cannot re-issue them (for write_file it never sees the
         * content; a tailnet caller is remote), so grant without
         * re-issuing. This path starts no call: no g_busy, no
         * g_once_entry, no finish hook (docs/integration-g.md
         * section 3). */
        if (perms_allow_once_grant(&entry)) {
            /* The outcome line is perms_grant_outcome's: what
             * the click did and what happens next for the
             * waiting call, in the mechanism's own terms. It
             * also goes up as a full Tether message: the
             * card's small dim line alone read as "nothing
             * happened" from the owner's seat (Dec 14). */
            char outcome[768];
            perms_grant_outcome(&entry, 0, outcome, sizeof outcome);
            perm_resolve(idx, outcome);
            add_message(KIND_TETHER, "Tether", outcome);
        } else {
            add_message(KIND_TETHER, "Tether",
                        "Allow once could not be done; the reason is "
                        "in app.journal in the data folder.");
        }
        refresh();
        return;
    }
    if (g_busy || perms_allow_once_in_flight()) {
        add_message(KIND_TETHER, "Tether",
                    "One call at a time: wait for the running call "
                    "to finish before allowing this one.");
        refresh();
        return;
    }
    if (perms_allow_once_begin(&entry, perms_reissue, NULL)) {
        g_once_entry = entry;
        g_busy = 1;
        perm_resolve(idx,
                     "re-issued; the temporary grant is removed "
                     "when the call finishes");
    } else {
        add_message(KIND_TETHER, "Tether",
                    "Allow once could not be done; the reason is "
                    "in app.journal in the data folder.");
    }
    refresh();
}

static void perm_deny(int idx) {
    MtPermEntry entry = g_perm_cards[idx].entry;
    perms_deny(&entry);
    perm_resolve(idx, "denied; nothing was written to grants.txt");
    refresh();
}

/* ---------- short-code pairing card (pairing-ease) ---------- */

static void sync_pair_card(void) {
    const MtPairRequest *req = pairing_current();
    if (!req) {
        if (g_pair_card.present && !g_pair_card.resolved) {
            /* The request ended on the server's side without a
             * decision from here: its time ran out, or the
             * client went away. The card says so and keeps no
             * live buttons. */
            g_pair_card.resolved = 1;
            snprintf(g_pair_card.outcome,
                     sizeof g_pair_card.outcome,
                     "the pairing request ended before a decision "
                     "(it expired, or the client disconnected)");
            memset(&g_pair_card.approve_rect, 0, sizeof(RECT));
            memset(&g_pair_card.deny_rect, 0, sizeof(RECT));
        }
        return;
    }
    if (!g_pair_card.present ||
        strcmp(g_pair_card.entry.key, req->key) != 0) {
        g_pair_card.entry = *req;
        g_pair_card.present = 1;
        g_pair_card.resolved = 0;
        g_pair_card.outcome[0] = '\0';
        memset(&g_pair_card.approve_rect, 0, sizeof(RECT));
        memset(&g_pair_card.deny_rect, 0, sizeof(RECT));
    }
}

static void poll_pairing(void) {
    pairing_poll();
    sync_pair_card();
}

static float pair_card_height(MtDraw *d, float text_w) {
    char text[MT_PAIR_CARD_BUF];
    pairing_format_card(&g_pair_card.entry, text, sizeof text);
    float th = mt_measure_text(d, text, text_w, 13.5f, 0);
    float h = CARD_PAD + 16.0f + 6.0f + th + 8.0f + CARD_PAD;
    h += g_pair_card.resolved ? 18.0f : 30.0f;
    return h;
}

static void pair_approve_card(void) {
    if (pairing_approve()) {
        g_pair_card.resolved = 1;
        snprintf(g_pair_card.outcome, sizeof g_pair_card.outcome,
                 "approved; the server is handing the client its "
                 "credential over its connection");
        add_message(KIND_TETHER, "Tether",
                    "Pairing approved. The server is handing the "
                    "client its own credential over its "
                    "connection; nothing was typed or read aloud.");
    } else {
        add_message(KIND_TETHER, "Tether",
                    "The pairing approval could not be written; "
                    "the request may have expired. The details "
                    "are in app.journal in the data folder.");
    }
    refresh();
}

static void pair_deny_card(void) {
    if (pairing_deny()) {
        g_pair_card.resolved = 1;
        snprintf(g_pair_card.outcome, sizeof g_pair_card.outcome,
                 "denied; the client was refused and its "
                 "connection closed");
        add_message(KIND_TETHER, "Tether",
                    "Pairing denied. The client was refused and "
                    "its connection closed.");
    } else {
        add_message(KIND_TETHER, "Tether",
                    "The pairing denial could not be written; "
                    "the request may have expired.");
    }
    refresh();
}

/* Allow forever, one click (face pass): the button completes
 * the grant in the act of clicking, through
 * perms_allow_forever_default (the entry's own recorded
 * subject as the pattern). The flow this replaces armed the
 * card and prefilled the chat input box, and only an Enter
 * press there wrote anything: from the owner's seat the click
 * itself did nothing (JD's live report, 2026-12-14). The
 * completion mirrors what the retired Enter path did after a
 * successful write, plan-aware outcome included. */
static void perm_allow_forever_now(int idx) {
    MtPermEntry entry = g_perm_cards[idx].entry;
    if (!perms_allow_forever_default(&entry)) {
        add_message(KIND_TETHER, "Tether",
                    "Allow forever could not be written; "
                    "the reason is in app.journal in the "
                    "data folder.");
        refresh();
        return;
    }
    /* Writing the grant is not the whole flow. Allow once
     * re-issues the call; Allow forever completes the request
     * the same way when the call is the app's own
     * (perms_forever_plan): re-issued at once under the new
     * permanent grant, with no transient grant involved, so
     * the allow-once finish hook does not apply. Other classes
     * belong to callers the app cannot re-issue for; the card
     * says the caller may retry. */
    char outcome[768];
    MtPermsForeverPlan plan = perms_forever_plan(&entry);
    if (plan == PERMS_FOREVER_REISSUE && !g_busy &&
        !perms_allow_once_in_flight() &&
        perms_reissue(entry.command, NULL) == 0) {
        g_busy = 1;
        snprintf(outcome, sizeof outcome,
                 "allowed forever: `%s` is now a "
                 "permanent line in grants.txt, "
                 "and the call was re-issued under "
                 "it", entry.command);
    } else if (plan == PERMS_FOREVER_REISSUE) {
        snprintf(outcome, sizeof outcome,
                 "allowed forever: `%s` is now a "
                 "permanent line in grants.txt. "
                 "The call was not re-issued (the "
                 "tether is busy or not connected); "
                 "run it again and the grant covers "
                 "it", entry.command);
    } else {
        /* Caller-retry: the outcome line is
         * perms_grant_outcome's, and it also goes up as a
         * full Tether message, for the same reason as in
         * perm_allow_once: the card's small dim line alone
         * read as "nothing happened" (Dec 14). */
        perms_grant_outcome(&entry, 1, outcome, sizeof outcome);
        perm_resolve(idx, outcome);
        add_message(KIND_TETHER, "Tether", outcome);
        refresh();
        return;
    }
    perm_resolve(idx, outcome);
    refresh();
}

/* The mode switch, confirmed (integration-e section 6). */
static void perm_mode_arm(void) {
    const char *target =
        strcmp(g_perm_mode, PERMS_MODE_ALWAYS_ALLOW) == 0
            ? PERMS_MODE_ASK_FIRST
            : PERMS_MODE_ALWAYS_ALLOW;
    snprintf(g_mode_confirm, sizeof g_mode_confirm, "%s", target);
    if (g_view != 0) set_view(0);
    if (strcmp(target, PERMS_MODE_ALWAYS_ALLOW) == 0)
        add_message(KIND_TETHER, "Tether",
                    "Switch permission mode to always-allow? Every "
                    "shell command will run without asking. The "
                    "change is written to tether.conf, journaled, "
                    "and takes effect on the next Connect. Press "
                    "Enter in the input box to confirm, Escape to "
                    "cancel.");
    else
        add_message(KIND_TETHER, "Tether",
                    "Switch permission mode to ask-first? Shell "
                    "commands will ask before they run unless a "
                    "grant in grants.txt already covers them. The "
                    "change is written to tether.conf, journaled, "
                    "and takes effect on the next Connect. Press "
                    "Enter in the input box to confirm, Escape to "
                    "cancel.");
    SetFocus(g_edit);
    refresh();
}

static void perm_mode_confirm(void) {
    char target[32];
    snprintf(target, sizeof target, "%s", g_mode_confirm);
    g_mode_confirm[0] = '\0';
    if (!perms_set_mode(target)) {
        add_message(KIND_TETHER, "Tether",
                    "The permission mode could not be written; "
                    "the reason is in app.journal in the data "
                    "folder.");
        refresh();
        return;
    }
    snprintf(g_perm_mode, sizeof g_perm_mode, "%s", target);
    char note[320];
    if (g_tstate == 2 && !g_busy && !perms_allow_once_in_flight() &&
        !g_updating) {
        on_connect_click(); /* disconnect */
        on_connect_click(); /* reconnect */
        snprintf(note, sizeof note,
                 "permission mode is now %s; the tether was "
                 "reconnected so it applies now.", target);
    } else if (g_tstate == 2) {
        snprintf(note, sizeof note,
                 "permission mode is now %s in tether.conf; the "
                 "tether is busy, so it takes effect on the next "
                 "Connect.", target);
    } else {
        snprintf(note, sizeof note,
                 "permission mode is now %s; it takes effect on "
                 "the next Connect.", target);
    }
    add_message(KIND_TETHER, "Tether", note);
    refresh();
}

static void perm_kill_switch(void) {
    if (perms_engage_kill_switch()) {
        /* F-01: the tray and indicator follow the stop at once,
         * without waiting for a poll the stopped server may
         * never answer. */
        g_input_status.kill_engaged = 1;
        mt_tray_set_input_status(&g_input_status);
        char path[1200], note[1500];
        perms_data_path(path, sizeof path, "tether.stop");
        snprintf(note, sizeof note,
                 "Kill switch engaged: tether.stop now exists at "
                 "%s. The tether server will exit before handling "
                 "its next request (an idle server exits on the "
                 "next call, not necessarily this instant). To "
                 "clear it, delete that file by hand; there is "
                 "deliberately no button for that, so the switch "
                 "is a deliberate act in both directions.", path);
        add_message(KIND_TETHER, "Tether", note);
    } else {
        add_message(KIND_TETHER, "Tether",
                    "The kill switch file could not be created; "
                    "see app.journal in the data folder.");
    }
    if (g_view != 0) set_view(0);
    refresh();
}

/* ---------- settings wiring (Area F) ---------- */

static MtSettingsView g_settings_view;
static MtCheckResult g_checks[MT_CHECK_COUNT];
static int g_check_count = 0;
static int g_show_checklist = 0;
static float g_settings_scroll = 0.0f;
static float g_settings_need = 0.0f;

/* Run the first-run probe and refresh both checklist surfaces
 * (the Chat card and the Settings view). Called at startup and
 * after every Settings save. The Eagle Ear probe is handed the
 * model directory the voice worker resolved (voice_model_dir),
 * so the check probes the folder the engine will actually
 * open; before the worker has probed, or with the DLL absent,
 * that is "", and the probe falls back to the engine's default
 * model location beside the app. */
static void run_first_run_checks(void) {
    wchar_t wexe[1024];
    char app_dir[1024] = "";
    if (GetModuleFileNameW(NULL, wexe, 1024) > 0) {
        wchar_t *slash = wcsrchr(wexe, L'\\');
        if (slash) *slash = L'\0';
        WideCharToMultiByte(CP_UTF8, 0, wexe, -1, app_dir,
                            sizeof app_dir, NULL, NULL);
    }
    MtSettings s;
    mt_settings_load(&s);
    char repo_buf[1024], agent_buf[512];
    MtFirstRunProbes probes;
    mt_first_run_probe(&probes, app_dir, &s, voice_model_dir(),
                       repo_buf, sizeof repo_buf,
                       agent_buf, sizeof agent_buf);
    g_check_count = mt_first_run_run(&probes, g_checks,
                                     MT_CHECK_COUNT);
    mt_settings_view_set_checks(&g_settings_view, g_checks,
                                g_check_count);
    g_show_checklist =
        !mt_first_run_blocking_pass(g_checks, g_check_count);
}

/* Phase 4 (F-38/U-16): palette reload. The Settings refresh
 * action and the palette timer both land here. */
static int palette_reload(int note) {
    int appearance = mt_palette_load_appearance();
    mt_palette_for_appearance(&g_palette, appearance, system_is_dark());
    char path[1024];
    int rc = 0;
    if (mt_palette_get_file(path, sizeof path) && path[0]) {
        char err[256];
        rc = mt_palette_watch_load(&g_palette_watch, path, &g_palette,
                                   err, sizeof err);
        if (rc == 1) {
            g_palette_file_active = 1;
            if (note) mt_settings_note_palette_result(
                &g_settings_view, "Palette file loaded; its colors "
                "now override the built-in palette where it names them.");
        } else if (rc == -1) {
            g_palette_file_active = 0;
            if (note) mt_settings_note_palette_result(&g_settings_view, err);
        } else {
            g_palette_file_active = 0;
            if (note) mt_settings_note_palette_result(
                &g_settings_view, "That palette file was not found; "
                "the built-in palette is in use.");
        }
    } else {
        g_palette_file_active = 0;
        if (note) mt_settings_note_palette_result(
            &g_settings_view, "No palette file is set; the built-in "
            "palette for the chosen appearance is in use.");
    }
    apply_palette();
    refresh();
    return rc;
}

/* Phase 4 (U-15): sync the popover + tray from live state. The
 * popover shows only what the app actually knows. */
static void account_sync(void) {
    memset(&g_account, 0, sizeof g_account);
    g_account.tstate = g_tstate;
    if (g_tstate == 2) {
        snprintf(g_account.server_name, sizeof g_account.server_name,
                 "%s", g_info.server_name);
        snprintf(g_account.server_version, sizeof g_account.server_version,
                 "%s", g_info.server_version);
    }
    MtSettings s;
    mt_settings_load(&s);
    snprintf(g_account.agent_command, sizeof g_account.agent_command,
             "%s", s.agent_command);
    snprintf(g_account.permission_mode, sizeof g_account.permission_mode,
             "%s", g_perm_mode);
    g_account.update_state = g_update_state;
    mt_tray_set_state(g_tstate);
}

static void settings_note_view_left(void) {
    /* The show-once tokens never outlive the Settings view. */
    mt_settings_clear_token_once(&g_settings_view);
    mt_settings_clear_srv_token_once(&g_settings_view);
}

/* Server setup (in-app setup): tether.conf was just rewritten
 * through the Settings surface. The server loads tether.conf
 * once at its start and has no reload signal, so, exactly
 * like a permission-mode change (perm_mode_confirm above),
 * a live, idle local tether is disconnected and reconnected,
 * which starts the server child fresh on the new file. When
 * that cannot happen, the status line says so plainly and
 * the change applies on the next Connect. */
static void srv_setup_applied_note(void) {
    if (g_tstate == 2 && !g_busy &&
        !perms_allow_once_in_flight() && !g_updating) {
        on_connect_click(); /* disconnect */
        on_connect_click(); /* reconnect: server re-reads conf */
        set_status("Server setup saved to tether.conf; the "
                   "tether was reconnected so the server "
                   "starts on the new configuration.");
    } else if (g_tstate == 2) {
        set_status("Server setup saved to tether.conf. The "
                   "tether is busy, so it applies on the next "
                   "Connect.");
    } else {
        set_status("Server setup saved to tether.conf. It "
                   "applies when you next press Connect.");
    }
}

/* The Server setup folder picker: the standard shell folder
 * dialog, wide to narrow like the attach picker's result.
 * The chosen path joins the view's PENDING roots list;
 * nothing is written until Apply server setup. */
static void srv_pick_root_folder(void) {
    wchar_t wdir[MAX_PATH];
    BROWSEINFOW bi;
    memset(&bi, 0, sizeof bi);
    bi.hwndOwner = g_hwnd;
    bi.pszDisplayName = wdir;
    bi.lpszTitle = L"Choose a file root folder for the server";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return; /* cancelled: the list is unchanged */
    if (SHGetPathFromIDListW(pidl, wdir)) {
        char path[SRVCONF_PATH_MAX];
        int n = WideCharToMultiByte(CP_UTF8, 0, wdir, -1, path,
                                    (int)sizeof path, NULL, NULL);
        if (n > 0)
            mt_settings_view_srv_add_root(&g_settings_view, path);
    }
    CoTaskMemFree(pidl);
}

static void handle_settings_click(MtSettingsClick c) {
    if (c == MT_SETTINGS_CLICK_PERMISSIONS) {
        /* Area E's surface is the Chat prompt cards plus the
         * rail permission controls; F never writes tether.conf. */
        set_view(0);
    } else if (c == MT_SETTINGS_CLICK_SAVED) {
        run_first_run_checks();
        palette_reload(1); /* appearance / palette_file may have changed */
        read_minimize_to_tray(); /* the toggle may have changed */
        /* Phase 3: act on a remote-settings change (the
         * transport lifecycle of integration-remote hook 7). */
        MtSettings s;
        mt_settings_load(&s);
        if (!g_remote_snap_valid) {
            remote_snapshot_take(&s);
        } else if (remote_tuple_changed(&s)) {
            int was_remote =
                strcmp(g_remote_snap.agent_transport, "remote") == 0;
            int now_remote =
                strcmp(s.agent_transport, "remote") == 0;
            remote_snapshot_take(&s);
            if (now_remote && !was_remote) {
                remote_connect(g_hwnd);
                remote_render_status_card();
            } else if (!now_remote && was_remote) {
                remote_shutdown();
            } else if (now_remote) {
                /* Remote fields changed under the live
                 * transport: restart so chatd reads them. */
                remote_shutdown();
                remote_connect(g_hwnd);
            }
        }
    } else if (c == MT_SETTINGS_CLICK_SRV_TOKEN_GENERATED ||
               c == MT_SETTINGS_CLICK_SRV_TOKEN_REPLACED ||
               c == MT_SETTINGS_CLICK_SRV_APPLIED) {
        /* tether.conf changed under a possibly running
         * server: reconnect an idle live tether so it starts
         * on the new configuration (see srv_setup_applied_note). */
        srv_setup_applied_note();
    } else if (c == MT_SETTINGS_CLICK_SRV_PICK_ROOT) {
        srv_pick_root_folder();
    } else if (c == MT_SETTINGS_CLICK_TOKEN_GENERATED ||
               c == MT_SETTINGS_CLICK_TOKEN_REPLACED) {
        /* A new chat pairing token is on disk (settings
         * integration note, hook 2): restart the transport so
         * the running chatd learns it from the file. The token
         * value never enters remote.c or this file. */
        if (chat_is_remote()) {
            remote_shutdown();
            remote_connect(g_hwnd);
        }
    } else if (c == MT_SETTINGS_CLICK_PAIR_APPROVED ||
               c == MT_SETTINGS_CLICK_PAIR_DENIED) {
        /* Short-code pairing: the decision file is the whole
         * interface. The server completes or ends the pairing
         * on its side; nothing here restarts. */
    } else if (c == MT_SETTINGS_CLICK_APPEARANCE) {
        palette_reload(1);
    } else if (c == MT_SETTINGS_CLICK_KEYS) {
        mt_keys_load(&g_keys); /* dispatch follows the saved bindings */
    }
    refresh();
}

/* ---------- voice (Area B) ---------- */

/* Snapshot the edit text as the committed base for dictation. */
static void dict_snapshot(void) {
    char *cur = get_edit_utf8();
    snprintf(g_dict_committed, sizeof g_dict_committed, "%s",
             cur ? cur : "");
    free(cur);
    g_dict_have_base = 1;
}

/* Show committed text plus an optional live-preview phrase. */
static void dict_show(const char *preview) {
    char buf[MAX_MESSAGE_TEXT * 2];
    if (preview && preview[0]) {
        snprintf(buf, sizeof buf, "%s%s%s", g_dict_committed,
                 g_dict_committed[0] ? " " : "", preview);
    } else {
        snprintf(buf, sizeof buf, "%s", g_dict_committed);
    }
    set_edit_utf8(buf);
}

static void voice_toggle(void) {
    if (voice_status() == VOICE_LISTENING) {
        voice_stop_dictation();
    } else {
        dict_snapshot();
        voice_start_dictation();
    }
    refresh();
}

/* Run one voice command's shell_exec: the command is the current
 * input-box text, mirroring edit_send's armed path. */
static void voice_run_shell(void) {
    char *cmd = get_edit_utf8();
    if (!cmd || !cmd[0]) {
        free(cmd);
        add_message(KIND_TETHER, "Voice",
                    "shell_exec needs a command in the input box; "
                    "nothing was run.");
        refresh();
        return;
    }
    add_message(KIND_USER, "You (shell_exec)", cmd);
    if (tether_call_shell(cmd) == 0) {
        g_busy = 1;
    } else {
        add_message(KIND_TETHER, "Tether",
                    "That command was not sent: the tether is not "
                    "connected, or another call is still running.");
    }
    free(cmd);
    refresh();
}

/* Dispatch a WM_VOICE_COMMAND payload: announce what was heard as
 * a card first, then run the mapped window action. */
static void voice_command_dispatch(VoiceCommand *cmd) {
    char action[sizeof cmd->action];
    char arg[sizeof cmd->arg];
    char card[600];
    snprintf(action, sizeof action, "%s", cmd->action);
    snprintf(arg, sizeof arg, "%s", cmd->arg);
    snprintf(card, sizeof card, "Voice command heard: %s", cmd->phrase);
    add_message(KIND_TETHER, "Voice", card);

    if (strcmp(action, "connect") == 0) {
        if (g_tstate == 2) {
            add_message(KIND_TETHER, "Voice",
                        "Already connected; nothing to do.");
        } else if (g_tstate == 1) {
            add_message(KIND_TETHER, "Voice",
                        "A connection attempt is already in progress.");
        } else {
            on_connect_click();
        }
    } else if (strcmp(action, "disconnect") == 0) {
        if (g_tstate == 2) {
            on_connect_click(); /* the Connect action toggles off */
        } else {
            add_message(KIND_TETHER, "Voice",
                        "Not connected; nothing to disconnect.");
        }
    } else if (strcmp(action, "run") == 0) {
        if (strcmp(arg, "shell_exec") == 0) {
            voice_run_shell();
        } else if (g_tstate != 2) {
            add_message(KIND_TETHER, "Voice",
                        "That tool cannot run: the tether is not "
                        "connected.");
        } else {
            run_tool(arg); /* same dispatch as a rail click */
        }
    } else if (strcmp(action, "check_for_updates") == 0) {
        on_update_click();
    } else if (strcmp(action, "send") == 0) {
        if (GetWindowTextLengthW(g_edit) <= 0) {
            add_message(KIND_TETHER, "Voice",
                        "Nothing to send: the input box is empty.");
        } else {
            edit_send();
        }
    } else if (strcmp(action, "stop") == 0) {
        if (g_agent_running) {
            chat_stop();
        } else if (g_shell_armed) {
            g_shell_armed = 0;
            add_message(KIND_TETHER, "Tether", "Shell command cancelled.");
        } else {
            add_message(KIND_TETHER, "Voice",
                        "Nothing is running to stop.");
        }
    } else {
        char unk[256];
        snprintf(unk, sizeof unk,
                 "That voice command action (\"%s\") is not one this "
                 "window knows; nothing was run.", action);
        add_message(KIND_TETHER, "Voice", unk);
    }
    refresh();
}

/* ---------- tools ---------- */

/* The generic guarded tool call with caller-supplied arguments
 * (Phase 4 wiring: the browser panel's takeover/resume button).
 * Same one-at-a-time discipline and failure card as run_tool. */
static void run_tool_args(const char *name, const char *args_json) {
    if (g_tstate != 2) return;
    if (g_busy) {
        add_message(KIND_TETHER, "Tether",
                    "A tool call is already running; one at a time "
                    "for now.");
        refresh();
        return;
    }
    if (tether_call(name, args_json) == 0) {
        g_busy = 1;
    } else {
        add_message(KIND_TETHER, "Tether",
                    "That call did not start: the tether is not "
                    "connected, or another call is still running.");
    }
    refresh();
}

static void run_tool(const char *name) {
    if (g_tstate != 2) return;
    if (g_busy) {
        add_message(KIND_TETHER, "Tether",
                    "A tool call is already running; one at a time "
                    "for now.");
        refresh();
        return;
    }
    if (strcmp(name, "shell_exec") == 0) {
        g_shell_armed = 1;
        add_message(KIND_TETHER, "Tether",
                    "shell_exec runs a command on this machine, under "
                    "the server's permission model. Type the command "
                    "in the box below and press Enter. In ask-first "
                    "mode the server records the request and refuses "
                    "it unless a grant in grants.txt matches; nothing "
                    "is silently allowed. Escape in the box cancels.");
        SetFocus(g_edit);
        refresh();
        return;
    }
    int rc;
    if (strcmp(name, "machine_status") == 0) {
        rc = tether_call("machine_status", "{}");
    } else if (strcmp(name, "read_journal") == 0) {
        rc = tether_call("read_journal", "{\"lines\":50}");
    } else if (strcmp(name, "repo_status") == 0) {
        wchar_t wdir[1024];
        char dir[2048];
        dir[0] = '\0';
        if (GetCurrentDirectoryW(1024, wdir))
            WideCharToMultiByte(CP_UTF8, 0, wdir, -1, dir, sizeof dir,
                                NULL, NULL);
        rc = tether_call_repo_status(dir);
    } else {
        rc = tether_call(name, "{}");
    }
    if (rc == 0) {
        g_busy = 1;
    } else {
        add_message(KIND_TETHER, "Tether",
                    "That call did not start: the tether is not "
                    "connected, or another call is still running.");
    }
    refresh();
}

/* ---------- connect / update buttons ---------- */

static void on_connect_click(void) {
    if (g_tstate == 1) return;
    if (g_tstate == 2) {
        /* Allow-once finish hook: a disconnect also ends the
         * in-flight call, so its temporary grant comes out. */
        if (perms_allow_once_in_flight())
            perms_allow_once_finish(&g_once_entry);
        KillTimer(g_hwnd, IDT_PERMS_POLL);
        tether_disconnect();
        g_tstate = 0;
        g_busy = 0;
        g_shell_armed = 0;
        panels_scroll_init(&g_rail_scroll); /* the next connect
                            homes the tools list at its first tool */
        g_rail_scroll_homed = 0;
        g_rail_bar = 0;
        g_listener_status[0] = '\0';
        g_input_poll_inflight = 0;
        input_status_set_unknown(); /* unreachable: unknown, not idle */
        set_status("not connected");
        add_message(KIND_TETHER, "Tether",
                    "Disconnected. The tether server was stopped; "
                    "nothing reaches this machine now.");
    } else {
        g_gen = tether_start(g_hwnd);
        if (g_gen == 0) {
            set_status("the connection attempt could not start");
        } else {
            g_tstate = 1;
            set_status("connecting...");
        }
    }
    refresh();
}

static void maybe_restore_after_update(void) {
    /* One-shot: set by the previous instance only when it
     * disconnected a live connection to apply an update and then
     * relaunched into this one. Consuming clears the marker. */
    if (update_consume_restore_connect() && g_tstate == 0)
        on_connect_click();
}

static void on_update_click(void) {
    if (g_updating) return;
    /* No disconnect here, ever. A check is side-effect-free; the
     * disconnect, when one is needed at all, is requested by the
     * apply flow itself at the moment it is about to pull, through
     * WM_TETHER_UPDATE_DISCONNECT below. */
    if (g_update_behind) {
        if (update_apply_start(g_hwnd) == 0) {
            g_updating = 1;
            g_update_state = MT_UPDATE_STATE_APPLYING;
        } else {
            add_message(KIND_TETHER, "Update",
                        "An update check or apply is already running.");
        }
    } else {
        if (update_check_start(g_hwnd) == 0) {
            g_updating = 1;
            g_update_state = MT_UPDATE_STATE_CHECKING;
        } else {
            add_message(KIND_TETHER, "Update",
                        "An update check or apply is already running.");
        }
    }
    refresh();
}

/* ---------- painting ---------- */

static float card_height(MtDraw *d, const Message *m, float text_w) {
    float text_h = mt_measure_text(d, m->text, text_w, 14.0f, 0);
    float h = 16.0f + 6.0f + text_h + CARD_PAD * 2.0f;
    if (m->image[0])
        h += card_image_height(m->image, text_w) + CARD_PAD;
    return h;
}

/* Roughly centered label in a button: the draw layer measures
 * heights, so centering uses a per-character estimate. */
static void draw_button_label(const char *text, float x, float y, float w,
                              float h, float size, MtColor color, int bold) {
    float tw = (float)strlen(text) * size * 0.50f;
    float tx = x + (w - tw) * 0.5f;
    if (tx < x + 4.0f) tx = x + 4.0f;
    mt_draw_text(g_draw, text, tx, y + (h - size) * 0.5f - 1.0f,
                 w, size + 4.0f, size, color, bold);
}

static void paint_title_buttons(float W) {
    float cy = TITLE_H * 0.5f;
    g_btn_min.left = (LONG)(W - BTN_W * 3);
    g_btn_min.top = 0;
    g_btn_min.right = (LONG)(W - BTN_W * 2);
    g_btn_min.bottom = (LONG)TITLE_H;
    g_btn_max.left = (LONG)(W - BTN_W * 2);
    g_btn_max.top = 0;
    g_btn_max.right = (LONG)(W - BTN_W);
    g_btn_max.bottom = (LONG)TITLE_H;
    g_btn_close.left = (LONG)(W - BTN_W);
    g_btn_close.top = 0;
    g_btn_close.right = (LONG)W;
    g_btn_close.bottom = (LONG)TITLE_H;

    /* Minimize: a plain horizontal bar. */
    if (g_hover_btn == 1)
        mt_draw_fill_rect(g_draw, (float)g_btn_min.left, 0, BTN_W,
                          TITLE_H - 1.0f, COL_BTN_HOVER);
    float cx = ((float)g_btn_min.left + (float)g_btn_min.right) * 0.5f;
    mt_draw_line(g_draw, cx - 5.0f, cy, cx + 5.0f, cy, COL_TEXT, 1.4f);

    /* Maximize / restore: an outlined square, or two overlapping
     * squares when the window is maximized. */
    if (g_hover_btn == 2)
        mt_draw_fill_rect(g_draw, (float)g_btn_max.left, 0, BTN_W,
                          TITLE_H - 1.0f, COL_BTN_HOVER);
    cx = ((float)g_btn_max.left + (float)g_btn_max.right) * 0.5f;
    if (!g_maximized) {
        mt_draw_stroke_round_rect(g_draw, cx - 5.0f, cy - 5.0f, 10.0f, 10.0f,
                                  1.0f, COL_TEXT, 1.3f);
    } else {
        MtColor bg = (g_hover_btn == 2) ? COL_BTN_HOVER : COL_CANVAS;
        mt_draw_stroke_round_rect(g_draw, cx - 2.0f, cy - 6.0f, 8.0f, 8.0f,
                                  1.0f, COL_TEXT, 1.2f);
        mt_draw_fill_rect(g_draw, cx - 6.0f, cy - 2.0f, 8.0f, 8.0f, bg);
        mt_draw_stroke_round_rect(g_draw, cx - 6.0f, cy - 2.0f, 8.0f, 8.0f,
                                  1.0f, COL_TEXT, 1.2f);
    }

    /* Close: a cross. Hover is the standard red. */
    MtColor close_glyph = COL_TEXT;
    if (g_hover_btn == 3) {
        mt_draw_fill_rect(g_draw, (float)g_btn_close.left, 0, BTN_W,
                          TITLE_H - 1.0f, COL_CLOSE_HOVER);
        close_glyph = COL_WHITE;
    }
    cx = ((float)g_btn_close.left + (float)g_btn_close.right) * 0.5f;
    mt_draw_line(g_draw, cx - 5.0f, cy - 5.0f, cx + 5.0f, cy + 5.0f,
                 close_glyph, 1.4f);
    mt_draw_line(g_draw, cx + 5.0f, cy - 5.0f, cx - 5.0f, cy + 5.0f,
                 close_glyph, 1.4f);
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
    paint_title_buttons(W);

    /* Left rail */
    mt_draw_fill_rect(g_draw, 0, TITLE_H, RAIL_W, H - TITLE_H, COL_RAIL);
    mt_draw_fill_rect(g_draw, RAIL_W - 1.0f, TITLE_H, 1.0f, H - TITLE_H, COL_BORDER);
    float ry = TITLE_H + 20.0f;
    /* Phase 4 (U-15): the MUSE header is the popover's home;
     * clicking it toggles the tether status popover. */
    g_account_btn_rect.left = (LONG)PAD;
    g_account_btn_rect.top = (LONG)ry;
    g_account_btn_rect.right = (LONG)(RAIL_W - PAD);
    g_account_btn_rect.bottom = (LONG)(ry + 24.0f);
    mt_draw_text(g_draw, "MUSE", PAD, ry, RAIL_W - PAD * 2, 20.0f, 15.0f, COL_ACCENT, 1);
    ry += 24.0f;
    mt_draw_text(g_draw, "One Muse, on the other end of the tether.",
                 PAD, ry, RAIL_W - PAD * 2, 44.0f, 12.0f, COL_DIM, 0);
    ry += 52.0f;
    mt_draw_fill_rect(g_draw, PAD, ry, RAIL_W - PAD * 2, 1.0f, COL_BORDER);
    ry += 14.0f;
    /* View switcher (Area D): seven entries, Ctrl+1..7. */
    for (int i = 0; i < MT_VIEW_COUNT; i++) {
        g_view_rects[i].left = (LONG)PAD;
        g_view_rects[i].top = (LONG)ry;
        g_view_rects[i].right = (LONG)(RAIL_W - PAD);
        g_view_rects[i].bottom = (LONG)(ry + 24.0f);
        if (g_view == i)
            mt_draw_fill_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2,
                                    24.0f, 6.0f, COL_ACCENT);
        else if (g_hover_view == i)
            mt_draw_fill_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2,
                                    24.0f, 6.0f, COL_BTN_HOVER);
        mt_draw_text(g_draw, VIEW_NAMES[i], PAD + 8.0f, ry + 4.0f,
                     RAIL_W - PAD * 2 - 8.0f, 16.0f, 12.5f,
                     g_view == i ? COL_WHITE : COL_TEXT, 0);
        ry += 26.0f;
    }
    ry += 8.0f;
    mt_draw_text(g_draw, "STATUS", PAD, ry, RAIL_W - PAD * 2, 16.0f, 11.0f, COL_DIM, 1);
    ry += 20.0f;
    float status_h = mt_measure_text(g_draw, g_status, RAIL_W - PAD * 2, 12.0f, 0);
    if (status_h < 16.0f) status_h = 16.0f;
    mt_draw_text(g_draw, g_status, PAD, ry, RAIL_W - PAD * 2,
                 status_h + 4.0f, 12.0f, COL_TEXT, 0);
    ry += status_h + 12.0f;
    /* Phase 2 (Area G): the listener line, only when the server
     * reported one (docs/integration-g.md section 4). */
    if (g_listener_status[0]) {
        char lbuf[160];
        snprintf(lbuf, sizeof lbuf, "listener: %s", g_listener_status);
        float lh = mt_measure_text(g_draw, lbuf, RAIL_W - PAD * 2,
                                   12.0f, 0);
        if (lh < 16.0f) lh = 16.0f;
        mt_draw_text(g_draw, lbuf, PAD, ry, RAIL_W - PAD * 2,
                     lh + 4.0f, 12.0f, COL_TEXT, 0);
        ry += lh + 12.0f;
    }

    /* Connect / Disconnect */
    g_connect_rect.left = (LONG)PAD;
    g_connect_rect.top = (LONG)ry;
    g_connect_rect.right = (LONG)(RAIL_W - PAD);
    g_connect_rect.bottom = (LONG)(ry + 34.0f);
    {
        const char *label = (g_tstate == 2) ? "Disconnect"
                          : (g_tstate == 1) ? "Connecting..."
                                            : "Connect";
        MtColor fill = COL_CARD;
        MtColor label_col = COL_TEXT;
        if (g_tstate == 0) {
            fill = g_hover_connect ? COL_ACCENT_HOVER : COL_ACCENT;
            label_col = COL_WHITE;
        } else if (g_tstate == 2) {
            fill = g_hover_connect ? COL_BTN_HOVER : COL_CARD;
        } else {
            label_col = COL_DIM;
        }
        mt_draw_fill_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2, 34.0f,
                                8.0f, fill);
        if (g_tstate == 2)
            mt_draw_stroke_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2,
                                      34.0f, 8.0f, COL_BORDER, 1.0f);
        draw_button_label(label, PAD, ry, RAIL_W - PAD * 2, 34.0f, 13.0f,
                          label_col, 1);
    }
    ry += 44.0f;

    /* Check for updates */
    g_update_rect.left = (LONG)PAD;
    g_update_rect.top = (LONG)ry;
    g_update_rect.right = (LONG)(RAIL_W - PAD);
    g_update_rect.bottom = (LONG)(ry + 30.0f);
    {
        const char *label = g_updating ? "Checking for updates..."
                          : g_update_behind ? "Update now"
                                            : "Check for updates";
        MtColor fill = (g_hover_update && !g_updating) ? COL_BTN_HOVER : COL_CARD;
        mt_draw_fill_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2, 30.0f,
                                8.0f, fill);
        mt_draw_stroke_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2, 30.0f,
                                  8.0f, COL_BORDER, 1.0f);
        draw_button_label(label, PAD, ry, RAIL_W - PAD * 2, 30.0f, 12.0f,
                          g_updating ? COL_DIM : COL_TEXT, 0);
    }
    ry += 46.0f;

    /* Permissions (Area E): pending badge, mode line, mode switch,
     * kill switch. The badge is a count, not a control: it appears
     * and disappears purely from perms_pending_count(). */
    if (perms_pending_count() > 0) {
        char badge[64];
        snprintf(badge, sizeof badge, "Permissions: %d pending",
                 perms_pending_count());
        mt_draw_fill_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2,
                                26.0f, 13.0f, COL_ACCENT);
        draw_button_label(badge, PAD, ry, RAIL_W - PAD * 2, 26.0f,
                          12.0f, COL_WHITE, 1);
        ry += 34.0f;
    }
    {
        char mode_line[64];
        snprintf(mode_line, sizeof mode_line, "permission_mode: %s",
                 g_perm_mode);
        mt_draw_text(g_draw, mode_line, PAD, ry, RAIL_W - PAD * 2,
                     16.0f, 11.5f, COL_DIM, 0);
        ry += 20.0f;
        g_mode_rect.left = (LONG)PAD;
        g_mode_rect.top = (LONG)ry;
        g_mode_rect.right = (LONG)(RAIL_W - PAD);
        g_mode_rect.bottom = (LONG)(ry + 26.0f);
        mt_draw_fill_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2,
                                26.0f, 8.0f, COL_CARD);
        mt_draw_stroke_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2,
                                  26.0f, 8.0f, COL_BORDER, 1.0f);
        draw_button_label("Switch permission mode", PAD, ry,
                          RAIL_W - PAD * 2, 26.0f, 12.0f, COL_TEXT, 0);
        ry += 32.0f;
        g_kill_rect.left = (LONG)PAD;
        g_kill_rect.top = (LONG)ry;
        g_kill_rect.right = (LONG)(RAIL_W - PAD);
        g_kill_rect.bottom = (LONG)(ry + 26.0f);
        mt_draw_stroke_round_rect(g_draw, PAD, ry, RAIL_W - PAD * 2,
                                  26.0f, 8.0f, COL_BORDER, 1.0f);
        draw_button_label("Kill switch", PAD, ry, RAIL_W - PAD * 2,
                          26.0f, 12.0f, COL_TEXT, 0);
        ry += 38.0f;
    }

    /* Tools, when connected */
    if (g_tstate == 2) {
        mt_draw_fill_rect(g_draw, PAD, ry, RAIL_W - PAD * 2, 1.0f, COL_BORDER);
        ry += 12.0f;
        mt_draw_text(g_draw, "TOOLS", PAD, ry, RAIL_W - PAD * 2, 16.0f,
                     11.0f, COL_DIM, 1);
        ry += 18.0f;
        mt_draw_text(g_draw, g_busy ? "one call at a time"
                                    : "click a tool to run it",
                     PAD, ry, RAIL_W - PAD * 2, 16.0f, 11.0f, COL_DIM, 0);
        ry += 20.0f;
        /* The list scrolls (workstation-readiness Defect 3): the
         * server serves 30 tools, more rows than fit under the
         * status block at ordinary window heights, and the list
         * used to run off the bottom of the window, unreachable.
         * It now gets the shared PanelsScroll model and a clip,
         * like the Chat stack: the wheel over the rail scrolls
         * it, the overlay scrollbar drags and pages, and a row
         * outside the clip keeps no live rect, so a click can
         * never land on a tool that is not on screen. */
        float tools_top = ry;
        float tools_view_h = (H - TITLE_H) - tools_top - 8.0f;
        if (tools_view_h < 28.0f) tools_view_h = 28.0f;
        int tool_rows = g_info.tool_count < TETHER_MAX_TOOLS
                            ? g_info.tool_count
                            : TETHER_MAX_TOOLS;
        panels_scroll_set_total(&g_rail_scroll, tool_rows * 28.0f);
        panels_scroll_clamp(&g_rail_scroll, tools_view_h);
        if (!g_rail_scroll_homed) {
            /* Home for a top-anchored list is its first row:
             * offset at max, shift 0. */
            g_rail_scroll.offset = panels_scroll_max(
                g_rail_scroll.total, tools_view_h);
            g_rail_scroll_homed = 1;
        }
        float shift = panels_scroll_top_shift(&g_rail_scroll,
                                              tools_view_h);
        g_rail_tools_top = tools_top;
        g_rail_tools_h = tools_view_h;
        mt_draw_clip_begin(g_draw, 0.0f, tools_top, RAIL_W,
                           tools_view_h);
        for (int i = 0; i < tool_rows; i++) {
            float row_y = tools_top - shift + i * 28.0f;
            if (!panels_scroll_row_visible(row_y, 26.0f, tools_top,
                                            tools_view_h)) {
                memset(&g_tool_rects[i], 0, sizeof(RECT));
                continue;
            }
            g_tool_rects[i].left = (LONG)PAD;
            g_tool_rects[i].top = (LONG)row_y;
            g_tool_rects[i].right = (LONG)(RAIL_W - PAD);
            g_tool_rects[i].bottom = (LONG)(row_y + 26.0f);
            if (g_hover_tool == i && !g_busy)
                mt_draw_fill_round_rect(g_draw, PAD, row_y,
                                        RAIL_W - PAD * 2, 26.0f, 6.0f,
                                        COL_BTN_HOVER);
            mt_draw_text(g_draw, g_info.tools[i], PAD + 8.0f,
                         row_y + 5.0f, RAIL_W - PAD * 2 - 8.0f, 18.0f,
                         12.5f, g_busy ? COL_DIM : COL_TEXT, 0);
        }
        mt_draw_clip_end(g_draw);
        /* Scrollbar overlay at the rail's right edge, shown only
         * when the list overflows: the Chat scrollbar's geometry
         * and behavior, on the shared model. */
        g_rail_bar = (g_rail_scroll.total > tools_view_h &&
                      tools_view_h > 0.0f);
        if (g_rail_bar) {
            float tx = RAIL_W - 10.0f;
            g_rail_track_y = tools_top + 2.0f;
            g_rail_track_h = tools_view_h - 4.0f;
            panels_scroll_thumb(&g_rail_scroll, tools_view_h,
                                g_rail_track_y, g_rail_track_h,
                                &g_rail_thumb_y, &g_rail_thumb_h);
            mt_draw_fill_round_rect(g_draw, tx, g_rail_track_y, 6.0f,
                                    g_rail_track_h, 3.0f, COL_BORDER);
            mt_draw_fill_round_rect(g_draw, tx - 1.0f, g_rail_thumb_y,
                                    8.0f, g_rail_thumb_h, 4.0f,
                                    (g_rail_drag || g_hover_rail_thumb)
                                        ? COL_ACCENT
                                        : COL_DIM);
            g_rail_bar_rect.left = (LONG)(tx - 3.0f);
            g_rail_bar_rect.top = (LONG)g_rail_track_y;
            g_rail_bar_rect.right = (LONG)(tx + 9.0f);
            g_rail_bar_rect.bottom = (LONG)(g_rail_track_y +
                                            g_rail_track_h);
            g_rail_thumb_rect.left = (LONG)(tx - 3.0f);
            g_rail_thumb_rect.top = (LONG)g_rail_thumb_y;
            g_rail_thumb_rect.right = (LONG)(tx + 9.0f);
            g_rail_thumb_rect.bottom = (LONG)(g_rail_thumb_y +
                                              g_rail_thumb_h);
        } else {
            memset(&g_rail_bar_rect, 0, sizeof(RECT));
            memset(&g_rail_thumb_rect, 0, sizeof(RECT));
        }
    }

    if (g_view == 0) {
    /* Message area, bottom-anchored like a chat */
    float area_x = RAIL_W + PAD;
    float area_w = W - area_x - PAD;
    float area_top = TITLE_H + 8.0f;
    /* First-run checklist card (Area F): pinned at the top of
     * the message area until every blocking check passes; the
     * message stack anchors below it. */
    if (g_show_checklist) {
        float used = mt_settings_paint_checklist_card(
            g_draw, g_checks, g_check_count, area_x, area_top,
            area_w);
        area_top += used + CARD_GAP;
    }
    float area_bottom = H - INPUT_H - 4.0f;
    if (g_images && mt_images_count(g_images) > 0)
        area_bottom -= STRIP_H;
    float text_w = area_w - CARD_PAD * 2.0f;

    float total = 0.0f;
    for (int i = 0; i < g_message_count; i++)
        total += card_height(g_draw, &g_messages[i], text_w) + CARD_GAP;
    for (int i = 0; i < g_perm_card_count; i++)
        total += perm_card_height(g_draw, &g_perm_cards[i], text_w) +
                 CARD_GAP;
    if (g_pair_card.present)
        total += pair_card_height(g_draw, text_w) + CARD_GAP;
    /* The stack's full measured height is the scroll range: every
     * card is reachable at any window size. set_total keeps a
     * scrolled-up reader's place when the stack grows (a new card,
     * a streaming line) and leaves a tail-following view pinned. */
    float view_h = area_bottom - area_top;
    g_chat_view_h = view_h;
    panels_scroll_set_total(&g_chat_scroll, total);
    panels_scroll_clamp(&g_chat_scroll, view_h);
    float y = area_bottom - total + g_chat_scroll.offset;

    mt_draw_clip_begin(g_draw, area_x, area_top, area_w, area_bottom - area_top);
    for (int i = 0; i < g_message_count; i++) {
        const Message *m = &g_messages[i];
        float h = card_height(g_draw, m, text_w);
        if (y + h >= area_top && y <= area_bottom) {
            mt_draw_fill_round_rect(g_draw, area_x, y, area_w, h, 10.0f,
                                    m->kind == KIND_USER ? COL_CARD_USER : COL_CARD);
            mt_draw_text(g_draw, m->label,
                         area_x + CARD_PAD, y + CARD_PAD, text_w, 16.0f,
                         11.0f, m->kind == KIND_TETHER ? COL_DIM : COL_ACCENT, 1);
            float text_y = y + CARD_PAD + 22.0f;
            if (m->image[0]) {
                float ih = card_image_height(m->image, text_w);
                char dir[1088], full[MT_IMAGE_PATH_MAX];
                sessions_dir(dir, sizeof dir);
                snprintf(full, sizeof full, "%s/%s", dir, m->image);
                MtBitmap *bmp = cache_bitmap(full);
                if (bmp) {
                    mt_draw_bitmap(g_draw, bmp, area_x + CARD_PAD,
                                   text_y, text_w, ih);
                } else {
                    mt_draw_fill_round_rect(g_draw, area_x + CARD_PAD,
                                            text_y, text_w, ih, 8.0f,
                                            COL_CARD);
                    mt_draw_text(g_draw, m->image,
                                 area_x + CARD_PAD + 8.0f, text_y + 8.0f,
                                 text_w - 16.0f, 16.0f, 11.0f, COL_DIM, 0);
                }
                text_y += ih + CARD_PAD;
            }
            mt_draw_text(g_draw, m->text, area_x + CARD_PAD,
                         text_y, text_w, h, 14.0f,
                         m->kind == KIND_ACTIVITY ? COL_DIM : COL_TEXT, 0);
        }
        y += h + CARD_GAP;
    }
    /* Permission prompt cards (Area E): after the messages, in
     * the same bottom-anchored stack. */
    for (int i = 0; i < g_perm_card_count; i++) {
        PermCard *c = &g_perm_cards[i];
        float h = perm_card_height(g_draw, c, text_w);
        if (y + h >= area_top && y <= area_bottom) {
            char text[PERMS_PROMPT_BUF];
            perms_format_prompt(&c->entry, text, sizeof text);
            float th = mt_measure_text(g_draw, text, text_w, 13.5f, 0);
            mt_draw_fill_round_rect(g_draw, area_x, y, area_w, h,
                                    10.0f, COL_CARD);
            mt_draw_stroke_round_rect(g_draw, area_x, y, area_w, h,
                                      10.0f, COL_ACCENT, 1.0f);
            mt_draw_text(g_draw, "Permission", area_x + CARD_PAD,
                         y + CARD_PAD, text_w, 16.0f, 11.0f,
                         COL_ACCENT, 1);
            mt_draw_text(g_draw, text, area_x + CARD_PAD,
                         y + CARD_PAD + 22.0f, text_w, th, 13.5f,
                         COL_TEXT, 0);
            float by = y + CARD_PAD + 22.0f + th + 8.0f;
            if (c->resolved) {
                mt_draw_text(g_draw, c->outcome, area_x + CARD_PAD,
                             by + 4.0f, text_w, 16.0f, 12.0f,
                             COL_DIM, 0);
                memset(&c->once_rect, 0, sizeof(RECT));
                memset(&c->forever_rect, 0, sizeof(RECT));
                memset(&c->deny_rect, 0, sizeof(RECT));
            } else {
                float bx = area_x + CARD_PAD;
                const struct { const char *label; float w; RECT *r; }
                btns[3] = {
                    { "Allow once", 110.0f, &c->once_rect },
                    { "Allow forever", 150.0f, &c->forever_rect },
                    { "Deny", 80.0f, &c->deny_rect },
                };
                for (int b = 0; b < 3; b++) {
                    mt_draw_fill_round_rect(g_draw, bx, by,
                                            btns[b].w, 28.0f, 8.0f,
                                            COL_CARD_USER);
                    mt_draw_stroke_round_rect(g_draw, bx, by,
                                              btns[b].w, 28.0f, 8.0f,
                                              COL_BORDER, 1.0f);
                    draw_button_label(btns[b].label, bx, by,
                                      btns[b].w, 28.0f, 12.0f,
                                      COL_TEXT, 0);
                    /* A button row scrolled out of the message
                     * area keeps no live rect: its card is clipped
                     * there, so a click there belongs to whatever
                     * is actually on screen. */
                    if (by + 28.0f >= area_top && by <= area_bottom) {
                        btns[b].r->left = (LONG)bx;
                        btns[b].r->top = (LONG)by;
                        btns[b].r->right = (LONG)(bx + btns[b].w);
                        btns[b].r->bottom = (LONG)(by + 28.0f);
                    } else {
                        memset(btns[b].r, 0, sizeof(RECT));
                    }
                    bx += btns[b].w + 8.0f;
                }
            }
        } else {
            /* Off-screen this paint (scrolled away): no stale
             * button rects may survive from an earlier paint. */
            memset(&c->once_rect, 0, sizeof(RECT));
            memset(&c->forever_rect, 0, sizeof(RECT));
            memset(&c->deny_rect, 0, sizeof(RECT));
        }
        y += h + CARD_GAP;
    }
    /* Short-code pairing card (pairing-ease): after the
     * permission cards, in the same stack. */
    if (g_pair_card.present) {
        PairCard *c = &g_pair_card;
        float h = pair_card_height(g_draw, text_w);
        if (y + h >= area_top && y <= area_bottom) {
            char text[MT_PAIR_CARD_BUF];
            pairing_format_card(&c->entry, text, sizeof text);
            float th = mt_measure_text(g_draw, text, text_w, 13.5f, 0);
            mt_draw_fill_round_rect(g_draw, area_x, y, area_w, h,
                                    10.0f, COL_CARD);
            mt_draw_stroke_round_rect(g_draw, area_x, y, area_w, h,
                                      10.0f, COL_ACCENT, 1.0f);
            mt_draw_text(g_draw, "Pairing", area_x + CARD_PAD,
                         y + CARD_PAD, text_w, 16.0f, 11.0f,
                         COL_ACCENT, 1);
            mt_draw_text(g_draw, text, area_x + CARD_PAD,
                         y + CARD_PAD + 22.0f, text_w, th, 13.5f,
                         COL_TEXT, 0);
            float by = y + CARD_PAD + 22.0f + th + 8.0f;
            if (c->resolved) {
                mt_draw_text(g_draw, c->outcome, area_x + CARD_PAD,
                             by + 4.0f, text_w, 16.0f, 12.0f,
                             COL_DIM, 0);
                memset(&c->approve_rect, 0, sizeof(RECT));
                memset(&c->deny_rect, 0, sizeof(RECT));
            } else {
                float bx = area_x + CARD_PAD;
                const struct { const char *label; float w; RECT *r; }
                btns[2] = {
                    { "Approve", 110.0f, &c->approve_rect },
                    { "Deny", 80.0f, &c->deny_rect },
                };
                for (int b = 0; b < 2; b++) {
                    mt_draw_fill_round_rect(g_draw, bx, by,
                                            btns[b].w, 28.0f, 8.0f,
                                            COL_CARD_USER);
                    mt_draw_stroke_round_rect(g_draw, bx, by,
                                              btns[b].w, 28.0f, 8.0f,
                                              COL_BORDER, 1.0f);
                    draw_button_label(btns[b].label, bx, by,
                                      btns[b].w, 28.0f, 12.0f,
                                      COL_TEXT, 0);
                    if (by + 28.0f >= area_top && by <= area_bottom) {
                        btns[b].r->left = (LONG)bx;
                        btns[b].r->top = (LONG)by;
                        btns[b].r->right = (LONG)(bx + btns[b].w);
                        btns[b].r->bottom = (LONG)(by + 28.0f);
                    } else {
                        memset(btns[b].r, 0, sizeof(RECT));
                    }
                    bx += btns[b].w + 8.0f;
                }
            }
        } else {
            memset(&c->approve_rect, 0, sizeof(RECT));
            memset(&c->deny_rect, 0, sizeof(RECT));
        }
        y += h + CARD_GAP;
    }
    mt_draw_clip_end(g_draw);

    /* Scrollbar: an overlay at the message area's right edge,
     * shown only when the stack overflows. The track is the full
     * area height; the thumb is the shared model's geometry. */
    g_chat_bar = (total > view_h && view_h > 0.0f);
    if (g_chat_bar) {
        float tx = area_x + area_w - 10.0f;
        g_chat_track_y = area_top + 2.0f;
        g_chat_track_h = view_h - 4.0f;
        panels_scroll_thumb(&g_chat_scroll, view_h, g_chat_track_y,
                            g_chat_track_h, &g_chat_thumb_y,
                            &g_chat_thumb_h);
        mt_draw_fill_round_rect(g_draw, tx, g_chat_track_y, 6.0f,
                                g_chat_track_h, 3.0f, COL_BORDER);
        mt_draw_fill_round_rect(g_draw, tx - 1.0f, g_chat_thumb_y,
                                8.0f, g_chat_thumb_h, 4.0f,
                                (g_chat_drag || g_hover_chat_thumb)
                                    ? COL_ACCENT
                                    : COL_DIM);
        g_chat_bar_rect.left = (LONG)(tx - 3.0f);
        g_chat_bar_rect.top = (LONG)g_chat_track_y;
        g_chat_bar_rect.right = (LONG)(tx + 9.0f);
        g_chat_bar_rect.bottom = (LONG)(g_chat_track_y + g_chat_track_h);
        g_chat_thumb_rect.left = (LONG)(tx - 3.0f);
        g_chat_thumb_rect.top = (LONG)g_chat_thumb_y;
        g_chat_thumb_rect.right = (LONG)(tx + 9.0f);
        g_chat_thumb_rect.bottom = (LONG)(g_chat_thumb_y + g_chat_thumb_h);
    } else {
        memset(&g_chat_bar_rect, 0, sizeof(RECT));
        memset(&g_chat_thumb_rect, 0, sizeof(RECT));
    }

    /* Thumbnail strip (Area C): pending attachments sit directly
     * above the input row; clicking one removes it. */
    if (g_images && mt_images_count(g_images) > 0) {
        float sy = H - INPUT_H - 4.0f - STRIP_H + 4.0f;
        float tx = RAIL_W + PAD;
        int n = mt_images_count(g_images);
        for (int i = 0; i < n; i++) {
            MtBitmap *bmp = cache_bitmap(mt_images_path(g_images, i));
            if (bmp)
                mt_draw_bitmap(g_draw, bmp, tx, sy + 4.0f, 64.0f, 44.0f);
            else
                mt_draw_fill_round_rect(g_draw, tx, sy + 4.0f, 64.0f,
                                        44.0f, 6.0f, COL_CARD);
            mt_draw_stroke_round_rect(g_draw, tx, sy + 4.0f, 64.0f,
                                      44.0f, 6.0f, COL_BORDER, 1.0f);
            g_thumb_rects[i].left = (LONG)tx;
            g_thumb_rects[i].top = (LONG)(sy + 4.0f);
            g_thumb_rects[i].right = (LONG)(tx + 64.0f);
            g_thumb_rects[i].bottom = (LONG)(sy + 48.0f);
            tx += 72.0f;
        }
        mt_draw_text(g_draw, "click a thumbnail to remove it",
                     tx + 8.0f, sy + 18.0f, 260.0f, 16.0f, 11.0f,
                     COL_DIM, 0);
    }

    /* Input row: a rounded shell behind the real EDIT control.
     * The Attach button sits left of the shell (Area C). */
    float ix = RAIL_W + PAD + ATTACH_W + 8.0f;
    float iy = H - INPUT_H + 12.0f;
    float iw = W - ix - PAD;
    {
        float ax = RAIL_W + PAD;
        mt_draw_fill_round_rect(g_draw, ax, iy + 6.0f, ATTACH_W, 28.0f,
                                8.0f,
                                g_hover_attach ? COL_BTN_HOVER : COL_CARD);
        mt_draw_stroke_round_rect(g_draw, ax, iy + 6.0f, ATTACH_W, 28.0f,
                                  8.0f, COL_BORDER, 1.0f);
        draw_button_label("Attach", ax, iy + 6.0f, ATTACH_W, 28.0f,
                          12.0f, COL_TEXT, 0);
        g_attach_rect.left = (LONG)ax;
        g_attach_rect.top = (LONG)(iy + 6.0f);
        g_attach_rect.right = (LONG)(ax + ATTACH_W);
        g_attach_rect.bottom = (LONG)(iy + 34.0f);
    }
    if (g_shell_armed) {
        const char *hint = "shell_exec: type a command, Enter runs it, Escape cancels";
        mt_draw_text(g_draw, hint, ix + iw - 430.0f, iy - 18.0f, 430.0f,
                     14.0f, 11.0f, COL_DIM, 0);
    }
    if (g_mode_confirm[0]) {
        char hint[128];
        snprintf(hint, sizeof hint,
                 "permission mode: Enter confirms the switch to %s, Escape cancels",
                 g_mode_confirm);
        mt_draw_text(g_draw, hint, ix, iy - 18.0f, iw, 14.0f, 11.0f,
                     COL_DIM, 0);
    }
    mt_draw_fill_round_rect(g_draw, ix, iy, iw, 40.0f, 10.0f, COL_CARD);
    mt_draw_stroke_round_rect(g_draw, ix, iy, iw, 40.0f, 10.0f, COL_BORDER, 1.0f);
    /* Mic button at the LEFT of the input shell (Stop keeps the
     * right), so dictation and Stop are usable at the same time.
     * The label names the action ("Mic") in every state but
     * listening: a degraded status (VOICE_ABSENT / VOICE_NO_MODEL
     * / VOICE_NO_MIC) never renames or dims the button, because
     * it is a control, not a readout. The state itself reaches
     * the user through the card the WM_VOICE_STATUS handler
     * posts, which prefers voice_status_detail()'s specific
     * line (which DLL stage failed, which model file is
     * missing, the microphone's own error) and which a click
     * re-posts. */
    {
        VoiceStatus vs = voice_status();
        const char *mic_label = "Mic";
        MtColor mic_fill = g_hover_mic ? COL_BTN_HOVER : COL_CARD;
        MtColor mic_text = COL_TEXT;
        if (vs == VOICE_LISTENING) {
            mic_label = "Listening...";
            mic_fill = COL_ACCENT;
            mic_text = COL_WHITE;
        }
        g_mic_rect.left = (LONG)(ix + 6.0f);
        g_mic_rect.top = (LONG)(iy + 6.0f);
        g_mic_rect.right = (LONG)(ix + 6.0f + MIC_W);
        g_mic_rect.bottom = (LONG)(iy + 34.0f);
        mt_draw_fill_round_rect(g_draw, ix + 6.0f, iy + 6.0f, MIC_W,
                                28.0f, 8.0f, mic_fill);
        mt_draw_stroke_round_rect(g_draw, ix + 6.0f, iy + 6.0f, MIC_W,
                                  28.0f, 8.0f, COL_BORDER, 1.0f);
        draw_button_label(mic_label, ix + 6.0f, iy + 6.0f, MIC_W, 28.0f,
                          12.0f, mic_text, 0);
    }
    if (g_agent_running) {
        float sx = ix + iw - 76.0f;
        g_stop_rect.left = (LONG)sx;
        g_stop_rect.top = (LONG)(iy + 6.0f);
        g_stop_rect.right = (LONG)(ix + iw - 12.0f);
        g_stop_rect.bottom = (LONG)(iy + 34.0f);
        mt_draw_fill_round_rect(g_draw, sx, iy + 6.0f, 64.0f, 28.0f,
                                8.0f,
                                g_hover_stop ? COL_BTN_HOVER : COL_CARD);
        mt_draw_stroke_round_rect(g_draw, sx, iy + 6.0f, 64.0f, 28.0f,
                                  8.0f, COL_BORDER, 1.0f);
        draw_button_label("Stop", sx, iy + 6.0f, 64.0f, 28.0f, 12.0f,
                          COL_TEXT, 0);
    } else {
        g_stop_rect.left = g_stop_rect.top = 0;
        g_stop_rect.right = g_stop_rect.bottom = 0;
    }
    } else if (g_view >= 1 && g_view <= 4) {
        float px = RAIL_W + PAD;
        float py = TITLE_H + 8.0f;
        panels_paint(g_draw, px, py, W - px - PAD, H - py - PAD);
    } else if (g_view == 6) {
        /* Browser view (Phase 4, U-07): the panel model renders
         * the Tether-side browser state lines and the Take
         * over / Resume button. Page content is never drawn:
         * there is no embedded renderer, and the model's last
         * line says so in the window itself. */
        float px = RAIL_W + PAD;
        float py = TITLE_H + 8.0f;
        float pw = W - px - PAD;
        mt_browser_panel_layout(&g_browser_panel, px, py, pw);
        char lines[MT_BROWSER_MAX_LINES][MT_BROWSER_LINE_MAX];
        int n = mt_browser_format_lines(&g_browser_panel.state,
                                        lines, MT_BROWSER_MAX_LINES);
        float ly = py + 44.0f;
        for (int i = 0; i < n; i++) {
            mt_draw_text(g_draw, lines[i], px, ly, pw, 20.0f, 13.0f,
                         COL_TEXT, 0);
            ly += 24.0f;
        }
        const char *blabel = g_browser_panel.state.takeover
                                 ? "Resume" : "Take over";
        mt_draw_fill_round_rect(g_draw, g_browser_panel.btn_x,
                                g_browser_panel.btn_y,
                                g_browser_panel.btn_w,
                                g_browser_panel.btn_h, 8.0f, COL_CARD);
        mt_draw_stroke_round_rect(g_draw, g_browser_panel.btn_x,
                                  g_browser_panel.btn_y,
                                  g_browser_panel.btn_w,
                                  g_browser_panel.btn_h, 8.0f,
                                  COL_BORDER, 1.0f);
        draw_button_label(blabel, g_browser_panel.btn_x,
                          g_browser_panel.btn_y,
                          g_browser_panel.btn_w,
                          g_browser_panel.btn_h, 12.0f, COL_TEXT, 0);
    } else {
        /* Settings view (Area F): painted by the module into the
         * content region, scrolled by re-painting above the
         * region under its clip. */
        float px = RAIL_W + PAD;
        float py = TITLE_H + 8.0f;
        float pw = W - px - PAD;
        float ph = H - py - PAD;
        float max_scroll = g_settings_need - ph;
        if (max_scroll < 0.0f) max_scroll = 0.0f;
        if (g_settings_scroll > max_scroll)
            g_settings_scroll = max_scroll;
        mt_draw_clip_begin(g_draw, px, py, pw, ph);
        /* The switch guard's fact, kept current at every paint
         * (settings integration note, hook 1). */
        g_settings_view.turn_running = g_agent_running;
        /* The setup wizard's live facts, same discipline
         * (face pass): whether the tether handshake completed,
         * and the server's version when it did. */
        g_settings_view.server_connected = g_info.ok;
        snprintf(g_settings_view.server_version,
                 sizeof g_settings_view.server_version, "%s",
                 g_info.ok ? g_info.server_version : "");
        g_settings_need = mt_settings_paint(
            g_draw, &g_settings_view, px, py - g_settings_scroll,
            pw, ph);
        mt_draw_clip_end(g_draw);
    }

    /* Phase 4 (U-15): the status popover overlays the content
     * area's top-left when open. */
    if (g_account_open) {
        account_sync();
        mt_account_paint(g_draw, &g_account, RAIL_W + PAD, TITLE_H + 8.0f,
                         360.0f);
    }

    /* Phase 4 (F-01): the persistent remote-input banner, drawn
     * last so nothing can cover it: a full-width strip directly
     * under the title bar whenever the view-model says visible
     * (live, yielded, stopped, or unknown). Idle is absent, per
     * the map's persistent-while-acting wording. Input control
     * is never silent and never invisible while it acts. */
    {
        MtInputIndicator ind;
        mt_input_indicator_model(&g_input_status, &ind);
        /* The quiet unknown strip shows while connected (the
         * server is reachable but has not reported, or its answer
         * could not be read). While disconnected the STATUS line
         * already says so, and the tray label names the unknown
         * input state; a banner then would only cover the rail. */
        if (ind.visible && (ind.level != 1 || g_tstate == 2)) {
            MtColor fill = COL_CARD;
            MtColor fg = COL_DIM;
            if (ind.level == 2 || ind.level == 4) {
                fill = COL_CLOSE_HOVER;
                fg = COL_WHITE;
            } else if (ind.level == 3) {
                fill = COL_ACCENT;
                fg = COL_WHITE;
            }
            mt_draw_fill_rect(g_draw, 0, TITLE_H, W, 30.0f, fill);
            mt_draw_text(g_draw, ind.text, PAD, TITLE_H + 3.0f,
                         W - PAD * 2, 15.0f, 13.0f, fg, 1);
            if (ind.detail[0])
                mt_draw_text(g_draw, ind.detail, PAD, TITLE_H + 17.0f,
                             W - PAD * 2, 12.0f, 10.5f, fg, 0);
        }
    }

    mt_draw_end(g_draw);
}

/* Append one streamed line to the in-progress agent card. */
static void agent_card_append(const char *line) {
    if (g_agent_card < 0 || g_agent_card >= g_message_count) return;
    Message *m = &g_messages[g_agent_card];
    size_t used = strlen(m->text);
    if (used > 0 && used + 1 < MAX_MESSAGE_TEXT) {
        m->text[used++] = '\n';
        m->text[used] = '\0';
    }
    size_t room = MAX_MESSAGE_TEXT - 1 - used;
    snprintf(m->text + used, room + 1, "%s", line ? line : "");
}

/* ---------- window controls ---------- */

static void toggle_maximize(void) {
    if (!g_maximized) {
        GetWindowRect(g_hwnd, &g_restore_rect);
        RECT wa;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        SetWindowPos(g_hwnd, NULL, wa.left, wa.top,
                     wa.right - wa.left, wa.bottom - wa.top, SWP_NOZORDER);
        g_maximized = 1;
    } else {
        SetWindowPos(g_hwnd, NULL, g_restore_rect.left, g_restore_rect.top,
                     g_restore_rect.right - g_restore_rect.left,
                     g_restore_rect.bottom - g_restore_rect.top,
                     SWP_NOZORDER);
        g_maximized = 0;
    }
    refresh();
}

/* Minimize, in the mode the config chose. Plain mode is the
 * ordinary taskbar minimize (the window carries WS_MINIMIZEBOX,
 * so the system menu, Alt+Space, and the taskbar all agree with
 * the title-bar button). Tray mode remembers the window's rect
 * and hides it to the tray icon instead. Every minimize path
 * (title-bar button, WM_SYSCOMMAND SC_MINIMIZE) funnels here, so
 * the mode is honored no matter how the minimize was asked for. */
static void window_minimize(void) {
    if (g_minimize_to_tray) {
        if (GetWindowRect(g_hwnd, &g_tray_rect))
            g_tray_rect_valid = 1;
        ShowWindow(g_hwnd, SW_HIDE);
    } else {
        ShowWindow(g_hwnd, SW_MINIMIZE);
    }
}

/* Bring the window back from the tray or the taskbar: a hidden
 * window reappears at the rect it was minimized from, an iconic
 * one restores the way Windows restores, and either way it takes
 * the foreground. */
static void window_restore(void) {
    if (!IsWindowVisible(g_hwnd)) {
        ShowWindow(g_hwnd, SW_SHOW);
        if (g_tray_rect_valid) {
            SetWindowPos(g_hwnd, NULL, g_tray_rect.left,
                         g_tray_rect.top,
                         g_tray_rect.right - g_tray_rect.left,
                         g_tray_rect.bottom - g_tray_rect.top,
                         SWP_NOZORDER);
            g_tray_rect_valid = 0;
        }
    } else if (IsIconic(g_hwnd)) {
        ShowWindow(g_hwnd, SW_RESTORE);
    }
    SetForegroundWindow(g_hwnd);
}

static int button_at(POINT pt) {
    if (PtInRect(&g_btn_close, pt)) return 3;
    if (PtInRect(&g_btn_max, pt)) return 2;
    if (PtInRect(&g_btn_min, pt)) return 1;
    return 0;
}

static int tool_at(POINT pt) {
    if (g_tstate != 2) return -1;
    for (int i = 0; i < g_info.tool_count && i < TETHER_MAX_TOOLS; i++)
        if (PtInRect(&g_tool_rects[i], pt)) return i;
    return -1;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            /* The minimize mode, from tether-app.conf; re-read
             * after every Settings save (handle_settings_click). */
            read_minimize_to_tray();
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
            /* Voice (Area B): never fails the app; the current
             * status arrives as WM_VOICE_STATUS. */
            g_images = mt_images_create();
            panels_scroll_init(&g_chat_scroll);
            panels_init();
            perms_init(); /* sweeps leftover transient grants */
            perms_poll();
            sync_perm_cards();
            poll_pairing();
            perms_get_mode(g_perm_mode, sizeof g_perm_mode);
            mt_settings_view_init(&g_settings_view);
            mt_browser_panel_init(&g_browser_panel);
            run_first_run_checks();
            /* Phase 4 surfaces: live bindings, palette, tray. */
            mt_keys_load(&g_keys);
            palette_reload(0);
            mt_tray_add(hwnd);
            account_sync();
            SetTimer(hwnd, 2 /* IDT_PALETTE_POLL */, 2000, NULL);
            voice_init(hwnd);
            SetFocus(g_edit);
            /* Resolve the active session and replay its turns as
             * cards (BUILD-OUT section 5). A missing or unreadable
             * active session starts a fresh one. */
            {
                MtSessionTurn *turns = NULL;
                int n = 0;
                int loaded = 0;
                if (mt_config_get("active_session", g_session_id,
                                  sizeof g_session_id) &&
                    mt_session_load(g_session_id, &turns, &n)) {
                    loaded = 1;
                    for (int i = 0; i < n; i++) {
                        MtSessionTurn *t = &turns[i];
                        int kind = KIND_TETHER;
                        if (strcmp(t->role, "user") == 0)
                            kind = KIND_USER;
                        else if (strcmp(t->role, "assistant") == 0)
                            kind = KIND_AGENT;
                        else if (strcmp(t->role, "tool") == 0)
                            kind = KIND_TOOL;
                        add_message_image(kind, t->label, t->text,
                                          t->image);
                    }
                    mt_session_free(turns, n);
                }
                if (!loaded) {
                    g_session_id[0] = '\0';
                    mt_session_create(g_session_id,
                                      sizeof g_session_id);
                }
            }
            /* Phase 3 (CHAT-SPAN 4.3, 4.4): with the remote
             * transport selected, start the rendezvous at
             * startup and render the current status as a card.
             * Local mode never touches the remote module. The
             * settings snapshot is taken either way, so the
             * first Settings save can act on a change. */
            {
                MtSettings s0;
                mt_settings_load(&s0);
                remote_snapshot_take(&s0);
            }
            if (chat_is_remote()) {
                remote_connect(hwnd);
                remote_render_status_card();
            }
            return 0;
        }
        case WM_SYSCOMMAND:
            /* Minimize asked for by the system (taskbar menu,
             * Alt+Space, the taskbar button's own toggle) takes
             * the same path as the title-bar button, so the
             * minimize-to-tray mode holds however it was asked. */
            if ((wp & 0xFFF0) == SC_MINIMIZE) {
                window_minimize();
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_SIZE:
            /* While iconic there is nothing to lay out, and the
             * draw target must not be resized to the 0x0 the
             * message reports: it keeps its last real size and
             * the restore repaint below redraws at full size. */
            if (wp == SIZE_MINIMIZED) return 0;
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
            if (!g_maximized) {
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
            }
            if (pt.y < (LONG)TITLE_H && pt.x < g_btn_min.left) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_NCLBUTTONDBLCLK:
            if (wp == HTCAPTION) {
                toggle_maximize();
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_MOUSEMOVE: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (g_chat_drag) {
                g_chat_scroll.offset =
                    panels_scroll_offset_for_thumb_y(
                        &g_chat_scroll, g_chat_view_h, g_chat_track_y,
                        g_chat_track_h,
                        (float)pt.y - g_chat_drag_grab);
                panels_scroll_clamp(&g_chat_scroll, g_chat_view_h);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g_rail_drag) {
                g_rail_scroll.offset =
                    panels_scroll_offset_for_thumb_y(
                        &g_rail_scroll, g_rail_tools_h, g_rail_track_y,
                        g_rail_track_h,
                        (float)pt.y - g_rail_drag_grab);
                panels_scroll_clamp(&g_rail_scroll, g_rail_tools_h);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (!g_mouse_tracked) {
                TRACKMOUSEEVENT tme;
                memset(&tme, 0, sizeof tme);
                tme.cbSize = sizeof tme;
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                g_mouse_tracked = 1;
            }
            int hb = button_at(pt);
            int hc = PtInRect(&g_connect_rect, pt) ? 1 : 0;
            int hu = PtInRect(&g_update_rect, pt) ? 1 : 0;
            int ht = tool_at(pt);
            int hs = (g_agent_running && PtInRect(&g_stop_rect, pt))
                         ? 1 : 0;
            int hm = PtInRect(&g_mic_rect, pt) ? 1 : 0;
            int ha = PtInRect(&g_attach_rect, pt) ? 1 : 0;
            int hv = -1;
            for (int i = 0; i < MT_VIEW_COUNT; i++)
                if (PtInRect(&g_view_rects[i], pt)) hv = i;
            int hct = (g_view == 0 && g_chat_bar &&
                       PtInRect(&g_chat_thumb_rect, pt)) ? 1 : 0;
            int hrt = (g_rail_bar &&
                       PtInRect(&g_rail_thumb_rect, pt)) ? 1 : 0;
            if (g_view == 5) {
                MtSettingsView *v = &g_settings_view;
                int hs2 = (pt.x >= v->save_x &&
                           pt.x <= v->save_x + v->save_w &&
                           pt.y >= v->save_y &&
                           pt.y <= v->save_y + v->save_h) ? 1 : 0;
                int hi2 = (pt.x >= v->signin_x &&
                           pt.x <= v->signin_x + v->signin_w &&
                           pt.y >= v->signin_y &&
                           pt.y <= v->signin_y + v->signin_h) ? 1 : 0;
                int hp2 = (pt.x >= v->perm_x &&
                           pt.x <= v->perm_x + v->perm_w &&
                           pt.y >= v->perm_y &&
                           pt.y <= v->perm_y + v->perm_h) ? 1 : 0;
                if (hs2 != v->hover_save || hi2 != v->hover_signin ||
                    hp2 != v->hover_perm) {
                    v->hover_save = hs2;
                    v->hover_signin = hi2;
                    v->hover_perm = hp2;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            if (hb != g_hover_btn || hc != g_hover_connect ||
                hu != g_hover_update || ht != g_hover_tool ||
                hs != g_hover_stop || hm != g_hover_mic ||
                ha != g_hover_attach || hv != g_hover_view ||
                hct != g_hover_chat_thumb ||
                hrt != g_hover_rail_thumb) {
                g_hover_btn = hb;
                g_hover_connect = hc;
                g_hover_update = hu;
                g_hover_tool = ht;
                g_hover_stop = hs;
                g_hover_mic = hm;
                g_hover_attach = ha;
                g_hover_view = hv;
                g_hover_chat_thumb = hct;
                g_hover_rail_thumb = hrt;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g_mouse_tracked = 0;
            if (g_hover_btn || g_hover_connect || g_hover_update ||
                g_hover_tool != -1 || g_hover_stop || g_hover_mic ||
                g_hover_attach || g_hover_view != -1 ||
                g_hover_chat_thumb || g_hover_rail_thumb) {
                g_hover_btn = 0;
                g_hover_connect = 0;
                g_hover_update = 0;
                g_hover_tool = -1;
                g_hover_stop = 0;
                g_hover_mic = 0;
                g_hover_attach = 0;
                g_hover_view = -1;
                g_hover_chat_thumb = 0;
                g_hover_rail_thumb = 0;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (g_account_open) {
                account_sync();
                int ac = mt_account_click(&g_account, (float)pt.x,
                                          (float)pt.y);
                g_account_open = 0;
                if (ac != MT_ACCOUNT_CLICK_NONE) {
                    /* Both buttons run the window's existing
                     * two-step update path (check, or apply when
                     * a check already found an update). */
                    on_update_click();
                }
                refresh();
                return 0;
            }
            if (PtInRect(&g_account_btn_rect, pt)) {
                g_account_open = 1;
                account_sync();
                refresh();
                return 0;
            }
            if (g_images) {
                int n = mt_images_count(g_images);
                for (int i = 0; i < n; i++) {
                    if (PtInRect(&g_thumb_rects[i], pt)) {
                        mt_images_remove(g_images, i);
                        refresh();
                        return 0;
                    }
                }
            }
            if (PtInRect(&g_attach_rect, pt)) {
                on_attach_click();
                return 0;
            }
            if (PtInRect(&g_btn_close, pt)) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (PtInRect(&g_btn_max, pt)) {
                toggle_maximize();
                return 0;
            }
            if (PtInRect(&g_btn_min, pt)) {
                window_minimize();
                return 0;
            }
            if (PtInRect(&g_connect_rect, pt)) {
                on_connect_click();
                return 0;
            }
            if (PtInRect(&g_update_rect, pt)) {
                on_update_click();
                return 0;
            }
            if (PtInRect(&g_mode_rect, pt)) {
                perm_mode_arm();
                return 0;
            }
            if (PtInRect(&g_kill_rect, pt)) {
                perm_kill_switch();
                return 0;
            }
            if (g_agent_running && PtInRect(&g_stop_rect, pt)) {
                chat_stop();
                return 0;
            }
            if (PtInRect(&g_mic_rect, pt)) {
                voice_toggle();
                return 0;
            }
            for (int i = 0; i < MT_VIEW_COUNT; i++) {
                if (PtInRect(&g_view_rects[i], pt)) {
                    set_view(i);
                    return 0;
                }
            }
            if (g_view == 6) {
                /* Browser view (Phase 4, U-07/U-11): the panel's
                 * one button asks for takeover or resume through
                 * the normal gated tool path; the next
                 * browser_status refresh is what flips the
                 * display. */
                MtBrowserClick bc = mt_browser_panel_click(
                    &g_browser_panel, (float)pt.x, (float)pt.y);
                if (bc == MT_BROWSER_CLICK_TAKEOVER) {
                    run_tool_args("browser_takeover",
                                  "{\"action\":\"takeover\"}");
                    return 0;
                }
                if (bc == MT_BROWSER_CLICK_RESUME) {
                    run_tool_args("browser_takeover",
                                  "{\"action\":\"resume\"}");
                    return 0;
                }
            }
            if (g_view == 5) {
                MtSettingsClick c = mt_settings_click(
                    &g_settings_view, (float)pt.x, (float)pt.y);
                if (c != MT_SETTINGS_CLICK_NONE) {
                    handle_settings_click(c);
                    return 0;
                }
            }
            if (g_view == 0 && g_chat_bar) {
                /* The scrollbar overlays the cards' right edge, so
                 * it claims its clicks before the cards do. */
                if (PtInRect(&g_chat_thumb_rect, pt)) {
                    g_chat_drag = 1;
                    g_chat_drag_grab = (float)pt.y - g_chat_thumb_y;
                    SetCapture(hwnd);
                    refresh();
                    return 0;
                }
                if (PtInRect(&g_chat_bar_rect, pt)) {
                    /* A track click pages toward the click. */
                    panels_scroll_page(&g_chat_scroll,
                                       pt.y < (LONG)g_chat_thumb_y ? 1 : -1,
                                       g_chat_view_h);
                    refresh();
                    return 0;
                }
            }
            if (g_rail_bar) {
                /* The rail scrollbar overlays the list's right
                 * edge, so it claims its clicks before the tool
                 * rows do (the Chat scrollbar's order, Defect 3). */
                if (PtInRect(&g_rail_thumb_rect, pt)) {
                    g_rail_drag = 1;
                    g_rail_drag_grab = (float)pt.y - g_rail_thumb_y;
                    SetCapture(hwnd);
                    refresh();
                    return 0;
                }
                if (PtInRect(&g_rail_bar_rect, pt)) {
                    /* A track click pages toward the click. */
                    panels_scroll_page(&g_rail_scroll,
                                       pt.y < (LONG)g_rail_thumb_y ? 1 : -1,
                                       g_rail_tools_h);
                    refresh();
                    return 0;
                }
            }
            if (g_view == 0) {
                if (g_pair_card.present && !g_pair_card.resolved) {
                    if (PtInRect(&g_pair_card.approve_rect, pt)) {
                        pair_approve_card();
                        return 0;
                    }
                    if (PtInRect(&g_pair_card.deny_rect, pt)) {
                        pair_deny_card();
                        return 0;
                    }
                }
                for (int i = g_perm_card_count - 1; i >= 0; i--) {
                    PermCard *c = &g_perm_cards[i];
                    if (c->resolved) continue;
                    if (PtInRect(&c->once_rect, pt)) {
                        perm_allow_once(i);
                        return 0;
                    }
                    if (PtInRect(&c->forever_rect, pt)) {
                        perm_allow_forever_now(i);
                        return 0;
                    }
                    if (PtInRect(&c->deny_rect, pt)) {
                        perm_deny(i);
                        return 0;
                    }
                }
            }
            int t = tool_at(pt);
            if (t >= 0) {
                run_tool(g_info.tools[t]);
                return 0;
            }
            if (g_view >= 1 && g_view <= 4) {
                PanelsAction act;
                memset(&act, 0, sizeof act);
                if (panels_click((float)pt.x, (float)pt.y, &act)) {
                    handle_panels_action(&act);
                    refresh();
                    return 0;
                }
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_LBUTTONUP:
            if (g_chat_drag) {
                g_chat_drag = 0;
                ReleaseCapture();
                refresh();
                return 0;
            }
            if (g_rail_drag) {
                g_rail_drag = 0;
                ReleaseCapture();
                refresh();
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_TETHER_CONNECTED: {
            TetherInfo *info = (TetherInfo *)lp;
            if (info) {
                if (info->generation == g_gen) {
                    if (info->ok) {
                        g_tstate = 2;
                        g_info = *info;
                        account_sync();
                        char st[256];
                        snprintf(st, sizeof st, "connected\nserver: %s %s",
                                 info->server_name, info->server_version);
                        set_status(st);
                        g_input_poll_inflight = 0; /* a new
                            connection supersedes any poll a stale
                            result could still be carrying */
                        panels_scroll_init(&g_rail_scroll);
                        g_rail_scroll_homed = 0; /* the new tool
                            list homes at its first tool */
                        g_listener_status[0] = '\0'; /* fills from
                            the first machine_status result */
                        char card[512];
                        snprintf(card, sizeof card,
                                 "Connected to the tether server (%s %s). "
                                 "Its tools are listed in the rail; click "
                                 "one to run it here.",
                                 info->server_name, info->server_version);
                        add_message(KIND_TETHER, "Tether", card);
                        /* Permissions (Area E): start the poll
                         * timer and surface anything already
                         * waiting in the requests log. */
                        SetTimer(hwnd, IDT_PERMS_POLL, 2000, NULL);
                        perms_poll();
                        sync_perm_cards();
                        poll_pairing();
                        perms_get_mode(g_perm_mode,
                                       sizeof g_perm_mode);
                    } else {
                        g_tstate = 0;
                        set_status(info->error);
                        add_message(KIND_TETHER, "Tether", info->error);
                    }
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                free(info);
            }
            return 0;
        }
        case WM_TETHER_RESULT: {
            TetherCallResult *res = (TetherCallResult *)lp;
            if (res) {
                /* Allow-once finish hook (Area E): the re-issued
                 * call's result arriving is what removes the
                 * temporary grant. Before the generation check,
                 * so a stale-generation result still finishes. */
                if (perms_allow_once_in_flight() &&
                    strcmp(res->tool, "shell_exec") == 0)
                    perms_allow_once_finish(&g_once_entry);
                if (res->generation == g_gen && g_tstate == 2) {
                    g_busy = 0;
                    /* Phase 4 (F-01): every input_status result
                     * refreshes the announcement indicator and the
                     * tray. A poll-issued result does so silently
                     * (no card); a result the user asked for by
                     * clicking the tool keeps its card. */
                    int input_poll = 0;
                    if (strcmp(res->tool, "input_status") == 0) {
                        input_poll = g_input_poll_inflight;
                        g_input_poll_inflight = 0;
                        input_status_refresh_from(res->text,
                                                  res->is_error);
                    }
                    if (!input_poll)
                        add_message(KIND_TOOL, res->tool,
                                    res->text ? res->text : "");
                    /* A shell_exec refusal writes a fresh log
                     * entry; poll now so its prompt card lands
                     * at once, not up to 2 s later. */
                    if (strcmp(res->tool, "shell_exec") == 0) {
                        perms_poll();
                        sync_perm_cards();
                    }
                    /* A task_reply result means the task's
                     * thread changed on disk; re-read the
                     * panels so the Tasks view shows it. */
                    if (strcmp(res->tool, "task_reply") == 0)
                        panels_refresh();
                    /* Phase 2 (Area G): the listener line rides
                     * the machine_status result text; parse it
                     * here, the only place that text exists. */
                    if (strcmp(res->tool, "machine_status") == 0) {
                        if (!perms_parse_listener_line(
                                res->text ? res->text : "",
                                g_listener_status,
                                sizeof g_listener_status))
                            g_listener_status[0] = '\0';
                    }
                    /* Phase 4 (U-07): browser_status result text
                     * refreshes the Browser view's panel state,
                     * the same arrival-point pattern. */
                    if (strcmp(res->tool, "browser_status") == 0) {
                        mt_browser_state_parse(
                            res->text ? res->text : "",
                            &g_browser_panel.state);
                    }
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                free(res->text);
                free(res);
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == 2 /* IDT_PALETTE_POLL */) {
                /* F-38 live reload: mtime poll, no watcher. A
                 * refused edit keeps the current palette and is
                 * noted in Settings, never spammed into Chat. */
                if (g_palette_file_active || g_palette_watch.path[0]) {
                    char err[256];
                    MtPalette next = g_palette;
                    int rc = mt_palette_maybe_reload(
                        &g_palette_watch, &next, err, sizeof err);
                    if (rc == 1) {
                        g_palette = next;
                        apply_palette();
                        mt_settings_note_palette_result(
                            &g_settings_view,
                            "Palette file changed on disk; the new "
                            "colors are in use.");
                        refresh();
                    } else if (rc == -1) {
                        mt_settings_note_palette_result(
                            &g_settings_view, err);
                    }
                }
                return 0;
            }
            if (wp == IDT_PERMS_POLL) {
                if (perms_poll() > 0) {
                    sync_perm_cards();
                    refresh();
                }
                /* Short-code pairing rides the same 2 s
                 * cadence: a request that arrives while the
                 * owner is looking elsewhere lands as a card. */
                if (pairing_poll() > 0) {
                    sync_pair_card();
                    refresh();
                } else {
                    sync_pair_card();
                }
                /* Phase 4 (F-01): poll input_status on the same
                 * 2 s cadence, through the same connection, only
                 * when no call is in flight (the wire is one call
                 * at a time; a busy window simply skips a beat,
                 * and the indicator keeps its last honest state). */
                if (g_tstate == 2 && !g_busy &&
                    !g_input_poll_inflight &&
                    tether_call("input_status", "{}") == 0) {
                    g_busy = 1;
                    g_input_poll_inflight = 1;
                }
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_TETHER_GONE:
            if ((unsigned)wp == g_gen && g_tstate == 2) {
                if (perms_allow_once_in_flight())
                    perms_allow_once_finish(&g_once_entry);
                KillTimer(hwnd, IDT_PERMS_POLL);
                g_tstate = 0;
                g_busy = 0;
                g_shell_armed = 0;
                g_listener_status[0] = '\0';
                g_input_poll_inflight = 0;
                input_status_set_unknown();
                set_status("the tether server stopped\n"
                           "Press Connect to start it again.");
                add_message(KIND_TETHER, "Tether",
                            "The tether server stopped. Press Connect "
                            "in the rail to start it again.");
                InvalidateRect(hwnd, NULL, FALSE);
            }
            account_sync(); /* tray + popover follow the loss */
            return 0;
        case WM_TETHER_UPDATE_STEP: {
            char *text = (char *)lp;
            if (text) {
                add_message(KIND_TETHER, "Update", text);
                free(text);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_TETHER_UPDATE_DISCONNECT: {
            /* Sent (not posted) by the apply worker, only after it
             * confirmed the checkout is behind and fast-forwardable.
             * Runs on this thread; the worker waits for the return. */
            if (g_tstate == 1 || g_busy) return UPDATE_DISC_REFUSED;
            if (g_tstate != 2) return UPDATE_DISC_WAS_IDLE;
            tether_disconnect();
            g_tstate = 0;
            g_busy = 0;
            g_shell_armed = 0;
            set_status("not connected");
            add_message(KIND_TETHER, "Tether",
                        "Disconnected for the update: the rebuild also "
                        "replaces tether-server.exe, which cannot be "
                        "overwritten while it is running. The new "
                        "version will reconnect on its own.");
            InvalidateRect(hwnd, NULL, FALSE);
            return UPDATE_DISC_WAS_CONNECTED;
        }
        case WM_TETHER_UPDATE_RECONNECT:
            /* A failed apply that had disconnected left this
             * instance running; reconnect it in place. */
            if (g_tstate == 0) on_connect_click();
            return 0;
        case WM_TETHER_UPDATE_DONE:
            g_updating = 0;
            if (wp == UPDATE_BEHIND) g_update_state = MT_UPDATE_STATE_BEHIND;
            else if (wp == UPDATE_UP_TO_DATE) g_update_state = MT_UPDATE_STATE_UP_TO_DATE;
            else if (wp == UPDATE_FAILED) g_update_state = MT_UPDATE_STATE_FAILED;
            else if (wp == UPDATE_RELAUNCHING) g_update_state = MT_UPDATE_STATE_APPLYING;
            account_sync();
            if (wp == UPDATE_BEHIND) {
                /* Nothing was changed or disconnected. The next
                 * update click is the apply click. */
                g_update_behind = 1;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            g_update_behind = 0;
            if (wp == UPDATE_RELAUNCHING) {
                /* The new binary is already starting; step aside. */
                DestroyWindow(hwnd);
                return 0;
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_AGENT_LINE: {
            char *line = (char *)lp;
            if (line) {
                agent_card_append(line);
                free(line);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_AGENT_ACTIVITY: {
            char *line = (char *)lp;
            if (line) {
                add_message(KIND_ACTIVITY, "agent", line);
                free(line);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_AGENT_DONE: {
            MtAgentDone *done = (MtAgentDone *)lp;
            if (done) {
                int was_remote = g_turn_remote;
                g_agent_running = 0;
                g_turn_remote = 0;
                layout_edit();
                if (done->spawn_failed) {
                    /* Drop the empty in-progress card; the failure
                     * card below is the whole story. */
                    if (g_agent_card >= 0 &&
                        g_agent_card < g_message_count &&
                        g_messages[g_agent_card].text[0] == '\0' &&
                        g_agent_card == g_message_count - 1) {
                        g_message_count--;
                    }
                    g_agent_card = -1;
                    add_message(KIND_TETHER, "Tether", done->error);
                } else {
                    /* Finalize the in-progress card with the full
                     * turn text, then persist the turn. */
                    if (g_agent_card >= 0 &&
                        g_agent_card < g_message_count) {
                        Message *m = &g_messages[g_agent_card];
                        snprintf(m->text, sizeof m->text, "%s",
                                 done->text ? done->text : "");
                        if (done->stopped) {
                            size_t used = strlen(m->text);
                            snprintf(m->text + used,
                                     sizeof m->text - used,
                                     "%s[stopped]",
                                     used ? "\n" : "");
                        }
                        if (done->exit_code != 0) {
                            size_t used = strlen(m->text);
                            snprintf(m->text + used,
                                     sizeof m->text - used,
                                     "%s[agent exited with code %d]",
                                     used ? "\n" : "",
                                     done->exit_code);
                        }
                    }
                    g_agent_card = -1;
                    mt_session_append(g_session_id, "assistant",
                                      "Muse",
                                      done->text ? done->text : "",
                                      "");
                    if (done->stopped)
                        mt_session_append(g_session_id, "tether",
                                          "Tether",
                                          "Turn stopped by the user.",
                                          "");
                    /* Phase 3 (CHAT-SPAN 3.7, 4.1): an
                     * error-bearing completion (the Leg B drop
                     * note, driver_gone) becomes a labeled app
                     * note in the record, not just on screen. */
                    if (done->error[0]) {
                        add_message(KIND_TETHER, "Tether",
                                    done->error);
                        mt_session_append(g_session_id, "tether",
                                          "Tether", done->error,
                                          "");
                    }
                    /* The session tool turn carrying the exact
                     * images_delivered wire word (4.1). */
                    if (was_remote) {
                        RemoteStatusInfo ri;
                        remote_get_status_info(&ri);
                        char note[64];
                        snprintf(note, sizeof note,
                                 "images_delivered: %s",
                                 ri.last_images_word);
                        mt_session_append(g_session_id, "tool",
                                          "Tether", note, "");
                        if (ri.last_done_truncated)
                            mt_session_append(
                                g_session_id, "tool", "Tether",
                                "reply truncated on the wire", "");
                    }
                }
                free(done->text);
                free(done);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_AGENT_GONE:
            if (chat_is_remote()) {
                /* Remote GONEs carry their transport generation
                 * in lParam; a stale one is not news. */
                if (lp != 0 && (unsigned)lp != remote_generation())
                    return 0;
                RemoteStatusInfo ri;
                remote_get_status_info(&ri);
                char txt[512];
                remote_status_text(ri.status, &ri, txt,
                                   sizeof txt);
                add_message(KIND_TETHER, "Tether", txt);
            } else {
                add_message(KIND_TETHER, "Tether",
                            "The session agent process exited "
                            "between turns; the next message starts "
                            "it again.");
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_AGENT_IMAGE: {
            /* Phase 3 (CHAT-SPAN 3.6): a tool result's image,
             * saved by remote.c to a temp file. Move it beside
             * the session and record the tool turn with it. */
            RemoteImage *image = (RemoteImage *)lp;
            if (image) {
                const char *base = image->temp_path;
                for (const char *p = image->temp_path; *p; p++)
                    if (*p == '/' || *p == '\\') base = p + 1;
                char dir[1088];
                sessions_dir(dir, sizeof dir);
                char dest[1200];
                snprintf(dest, sizeof dest, "%s/%s", dir, base);
                if (CopyFileA(image->temp_path, dest, FALSE)) {
                    char text[512];
                    snprintf(text, sizeof text,
                             "tool result image: %s",
                             image->name);
                    mt_session_append(g_session_id, "tool",
                                      "Tether", text, base);
                    add_message_image(KIND_ACTIVITY, "agent", text,
                                      base);
                }
                DeleteFileA(image->temp_path);
                free(image->name);
                free(image->temp_path);
                free(image);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            /* Ctrl+Alt+Space when the window itself (not the edit
             * control) has focus: the same dictation toggle. A
             * press reaches only the focused control, so this and
             * edit_proc's handling never double-toggle. */
            if (voice_hotkey(msg, wp)) {
                voice_toggle();
                return 0;
            }
            if (msg == WM_KEYDOWN && view_hotkey(msg, wp)) return 0;
            if (msg == WM_KEYDOWN && chat_scroll_key(wp)) return 0;
            if (msg == WM_KEYDOWN && g_view == 5 &&
                g_settings_view.key_capture >= 0) {
                /* Phase 4 (F-43): a keyboard row is armed; this
                 * press is the new binding, not a Settings key. */
                handle_settings_click(mt_settings_capture_key(
                    &g_settings_view,
                    (GetKeyState(VK_CONTROL) & 0x8000) != 0,
                    (GetKeyState(VK_MENU) & 0x8000) != 0,
                    (GetKeyState(VK_SHIFT) & 0x8000) != 0,
                    (int)wp));
                refresh();
                return 0;
            }
            if (msg == WM_KEYDOWN && g_view == 5) {
                /* Settings field keys (Area F). */
                if (wp == VK_TAB) {
                    mt_settings_key(&g_settings_view,
                                    (GetKeyState(VK_SHIFT) & 0x8000)
                                        ? MT_SETTINGS_KEY_SHIFT_TAB
                                        : MT_SETTINGS_KEY_TAB);
                    refresh();
                    return 0;
                }
                if (wp == VK_RETURN) {
                    handle_settings_click(mt_settings_key(
                        &g_settings_view, MT_SETTINGS_KEY_ENTER));
                    return 0;
                }
                if (wp == VK_ESCAPE) {
                    mt_settings_key(&g_settings_view,
                                    MT_SETTINGS_KEY_ESCAPE);
                    refresh();
                    return 0;
                }
                if (wp == VK_DELETE) {
                    if (mt_settings_char(&g_settings_view, 127))
                        refresh();
                    return 0;
                }
                if (wp == VK_BACK) {
                    if (mt_settings_char(&g_settings_view, 8))
                        refresh();
                    return 0;
                }
            }
            if (msg == WM_KEYDOWN && g_view >= 1 && g_view <= 4) {
                int code = -1;
                switch (wp) {
                    case VK_UP: code = PANELS_KEY_UP; break;
                    case VK_DOWN: code = PANELS_KEY_DOWN; break;
                    case VK_PRIOR: code = PANELS_KEY_PAGE_UP; break;
                    case VK_NEXT: code = PANELS_KEY_PAGE_DOWN; break;
                    case VK_HOME: code = PANELS_KEY_HOME; break;
                    case VK_END: code = PANELS_KEY_END; break;
                    case VK_RETURN: code = PANELS_KEY_ENTER; break;
                    case VK_F5: code = PANELS_KEY_REFRESH; break;
                    default: break;
                }
                if (code >= 0) {
                    PanelsAction act;
                    memset(&act, 0, sizeof act);
                    if (panels_key(code, &act)) {
                        handle_panels_action(&act);
                        refresh();
                        return 0;
                    }
                }
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_CHAR:
            if (g_view == 5 && g_settings_view.key_capture >= 0)
                return 0; /* capture in progress: no field typing */
            if (g_view == 5 && wp >= 32 && wp != 127) {
                if (mt_settings_char(&g_settings_view, (int)wp))
                    refresh();
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_MOUSEWHEEL:
            /* Over the rail, the wheel scrolls the tools list,
             * not the view (Defect 3). */
            if (rail_wheel(wp, lp)) return 0;
            if (g_view == 0) {
                /* Fractional steps, so precision wheels and
                 * touchpads scroll proportionally, not in whole
                 * notches only. */
                float steps = (float)GET_WHEEL_DELTA_WPARAM(wp) /
                              (float)WHEEL_DELTA;
                panels_scroll_wheel_steps(&g_chat_scroll, steps,
                                          g_chat_view_h);
                refresh();
                return 0;
            }
            if (g_view >= 1 && g_view <= 4) {
                POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
                ScreenToClient(hwnd, &pt);
                panels_wheel_at((float)pt.x, (float)pt.y,
                                GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
                refresh();
                return 0;
            }
            if (g_view == 5) {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                g_settings_scroll -= (float)delta / WHEEL_DELTA * 40.0f;
                if (g_settings_scroll < 0.0f) g_settings_scroll = 0.0f;
                refresh();
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_VOICE_PARTIAL: {
            char *preview = (char *)lp;
            if (preview) {
                if (!g_dict_have_base) dict_snapshot();
                dict_show(preview);
                free(preview);
            }
            return 0;
        }
        case WM_VOICE_FINAL: {
            char *phrase = (char *)lp;
            if (phrase) {
                if (!g_dict_have_base) dict_snapshot();
                /* The phrase becomes committed text, appended
                 * after existing text with a separating space.
                 * Dictation never sends. */
                if (phrase[0]) {
                    size_t used = strlen(g_dict_committed);
                    snprintf(g_dict_committed + used,
                             sizeof g_dict_committed - used, "%s%s",
                             used ? " " : "", phrase);
                }
                dict_show(NULL);
                free(phrase);
            }
            return 0;
        }
        case WM_VOICE_STATUS: {
            VoiceStatus vs = (VoiceStatus)wp;
            char *detail = (char *)lp;
            add_message(KIND_TETHER, "Voice",
                        detail ? detail : voice_status_text(vs));
            if (detail) free(detail);
            InvalidateRect(hwnd, NULL, FALSE); /* mic button follows */
            return 0;
        }
        case WM_VOICE_COMMAND: {
            VoiceCommand *cmd = (VoiceCommand *)lp;
            if (cmd) {
                voice_command_dispatch(cmd);
                free(cmd);
            }
            return 0;
        }
        case MT_TRAY_MESSAGE: {
            /* Phase 4 (U-13): tray icon callbacks. A click
             * restores a hidden or minimized window (to the rect
             * it was minimized from) and hides a visible one; a
             * double-click only ever restores. Both decisions go
             * through the bench-tested gesture model (tray.h):
             * a double-click arrives as UP, DBLCLK, UP, and the
             * model spends the trailing UP as part of the same
             * gesture instead of a second, separate click. */
            if (lp == WM_LBUTTONUP) {
                int act = mt_tray_gesture_action(
                    &g_tray_gesture, MT_TRAY_EVENT_UP,
                    IsWindowVisible(hwnd) != 0, IsIconic(hwnd) != 0);
                if (act == MT_TRAY_ACT_RESTORE) window_restore();
                else if (act == MT_TRAY_ACT_HIDE)
                    ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            if (lp == WM_LBUTTONDBLCLK) {
                int act = mt_tray_gesture_action(
                    &g_tray_gesture, MT_TRAY_EVENT_DBLCLK,
                    IsWindowVisible(hwnd) != 0, IsIconic(hwnd) != 0);
                if (act == MT_TRAY_ACT_RESTORE) window_restore();
                return 0;
            }
            if (lp == WM_RBUTTONUP) {
                mt_tray_show_menu(hwnd, IsWindowVisible(hwnd) != 0);
                return 0;
            }
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == MT_TRAY_CMD_TOGGLE_WINDOW) {
                if (IsWindowVisible(hwnd) && !IsIconic(hwnd))
                    ShowWindow(hwnd, SW_HIDE);
                else window_restore();
                return 0;
            }
            if (LOWORD(wp) == MT_TRAY_CMD_PANIC_STOP) {
                /* Phase 4 F-01 (U-13): the tray panic stop. It is
                 * the rail kill switch's own action (writes
                 * tether.stop, journals, and says so in a card):
                 * one home, one mechanism, no second stop path. */
                perm_kill_switch();
                return 0;
            }
            if (LOWORD(wp) == MT_TRAY_CMD_QUIT) {
                DestroyWindow(hwnd);
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_DESTROY:
            /* Voice first: its worker posts to this window, so it
             * must be stopped before the window goes away. */
            mt_tray_remove();
            voice_shutdown();
            agent_shutdown();
            remote_shutdown(); /* safe when never started */
            tether_disconnect();
            panels_shutdown();
            if (g_images) mt_images_destroy(g_images);
            for (int i = 0; i < 32; i++)
                if (g_bmp_cache[i].bmp)
                    mt_draw_bitmap_destroy(g_bmp_cache[i].bmp);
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

    /* After a self-update relaunch, the previous binary sits beside
     * this one as muse-tether-app.old.exe. It is not running (this
     * is), so remove it. Best effort: a locked leftover is harmless
     * and the next update replaces it anyway. */
    {
        wchar_t self[1024];
        if (GetModuleFileNameW(NULL, self, 1024)) {
            wchar_t oldp[1040];
            _snwprintf(oldp, 1040, L"%s", self);
            size_t n = wcslen(oldp);
            if (n > 4 && _wcsicmp(oldp + n - 4, L".exe") == 0)
                oldp[n - 4] = L'\0';
            size_t m = wcslen(oldp);
            _snwprintf(oldp + m, 1040 - m, L".old.exe");
            DeleteFileW(oldp);
        }
    }

    add_message(KIND_TETHER, "Tether",
                "Good day. This is the Muse Tether window: one window, "
                "one Muse, nothing in between. Press Connect in the "
                "rail to start the tether server on this machine, then "
                "click a tool in the rail to run it. Type below to "
                "talk to the configured agent; if none is configured "
                "yet, the shell tells you so and names the remedy.");

    WNDCLASSW wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DROPSHADOW | CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); /* IDC_ARROW */
    /* The application icon resource (app/app.rc): the taskbar
     * button and the window's own identity carry it, and the tray
     * loads the same resource (app/tray.c). NULL is survivable (a
     * build without the resource) but is not the shipped shape. */
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(MT_APP_ICON_RES_ID));
    wc.lpszClassName = L"MuseTetherApp";
    RegisterClassW(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int w = 980, h = 660;
    /* WS_MINIMIZEBOX makes minimize a real window state rather
     * than a favor ShowWindow does a popup: the system menu gains
     * Minimize, the taskbar button restores, and the title-bar
     * button, Alt+Space, and the taskbar all agree. (Maximize
     * stays hand-rolled in toggle_maximize, so no WS_MAXIMIZEBOX:
     * DefWindowProc's maximize would cover the taskbar.) */
    g_hwnd = CreateWindowExW(0, L"MuseTetherApp", L"Muse Tether",
        WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
        (sw - w) / 2, (sh - h) / 2, w, h,
        NULL, NULL, inst, NULL);
    if (!g_hwnd) return 1;

    MARGINS margins = { 1, 1, 1, 1 };
    DwmExtendFrameIntoClientArea(g_hwnd, &margins);

    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    maybe_restore_after_update();

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return (int)msg.wParam;
}
