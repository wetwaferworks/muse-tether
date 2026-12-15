/* browser_panel.h - the U-07 browser panel model (Phase 4,
 * docs/OPENBOT-FEATURE-MAP.md U-07, per F-11).
 *
 * The panel shows the driven browser's page STATE as reported
 * by the server's browser_status tool: open/closed, the URL,
 * the profile, the takeover flag (U-11), and the downloads
 * root (F-13). It never renders a web view: the Tether has no
 * embedded renderer (the F-11 ruling), so there is nothing to
 * render with, and this module does not pretend otherwise.
 *
 * Shape follows the panels.c idiom: a state struct, pure
 * parse/format functions (natively unit-tested on the bench),
 * and hit-rect logic where the layout step records the Take
 * over / Resume button's rect and the click step answers from
 * it. The window wiring (a rail entry, forwarding paint and
 * clicks, issuing the browser_takeover tool call the click
 * asks for) is the coordinator's step; see
 * docs/integration-phase4-browser.md section 6.
 *
 * F-12 selection storage also lives here: the selected profile
 * name is kept in tether-app.conf (key browser_profile) through
 * app/config.h, outside the session files, so it survives
 * restarts and never enters a session export. */
#ifndef MUSE_TETHER_BROWSER_PANEL_H
#define MUSE_TETHER_BROWSER_PANEL_H

#include <stddef.h>

#define MT_BROWSER_URL_MAX 1024
#define MT_BROWSER_NAME_MAX 64
#define MT_BROWSER_LINE_MAX 256
#define MT_BROWSER_MAX_LINES 8

typedef struct {
    int open;        /* a page is open through the Tether */
    char url[MT_BROWSER_URL_MAX];
    char profile[MT_BROWSER_NAME_MAX]; /* "" = default profile */
    int takeover;    /* 1: user has control; agent is paused */
    int cdp_connected; /* 1: a DevTools (CDP) session is live */
    char downloads_root[MT_BROWSER_URL_MAX];
    int downloads_is_root;
    int profiles_share_dir; /* F-12 isolation warning present */
} MtBrowserState;

void mt_browser_state_init(MtBrowserState *st);

/* Parse browser_status tool text ("key: value" lines, the exact
 * shape server/browser.c emits) into *st. Unknown lines are
 * ignored; missing keys keep their init values. Returns 1 when
 * at least the browser: line was seen. */
int mt_browser_state_parse(const char *status_text, MtBrowserState *st);

/* Format the state's display lines (no web content, ever).
 * Returns the number of lines written (<= max). */
int mt_browser_format_lines(const MtBrowserState *st,
                            char lines[][MT_BROWSER_LINE_MAX], int max);

/* ---------- Take over / Resume affordance ---------- */

typedef enum {
    MT_BROWSER_CLICK_NONE = 0,
    MT_BROWSER_CLICK_TAKEOVER, /* ask for browser_takeover takeover */
    MT_BROWSER_CLICK_RESUME    /* ask for browser_takeover resume */
} MtBrowserClick;

typedef struct {
    MtBrowserState state;
    float btn_x, btn_y, btn_w, btn_h; /* from the last layout */
} MtBrowserPanel;

void mt_browser_panel_init(MtBrowserPanel *p);

/* Record the button rect for a panel laid out at (x, y, w):
 * the button sits at the top-right of the panel's header row.
 * Call on every layout/paint, as panels.c recomputes its hit
 * table on every paint. */
void mt_browser_panel_layout(MtBrowserPanel *p, float x, float y, float w);

/* Answer a click from the last layout's rect: TAKEOVER when the
 * agent has control, RESUME when the user does, NONE outside
 * the button. The panel does not change its own state here:
 * the window issues the tool call and the next browser_status
 * refresh is what flips the display. */
MtBrowserClick mt_browser_panel_click(const MtBrowserPanel *p,
                                      float px, float py);

/* ---------- F-12 profile selection (app config) ---------- */

/* The selected profile name into out; returns 1 when one is
 * set. No selection is the browser's default profile. */
int mt_browser_profile_get_selected(char *out, size_t out_len);

/* Store the selection ("" clears it). The name must satisfy
 * the same validity rule as the server's profile names; an
 * invalid name is refused and nothing is written. */
int mt_browser_profile_set_selected(const char *name);

/* 1 when name satisfies the profile-name rule (the app's copy;
 * server/browser.c carries the same rule for its side). */
int mt_browser_profile_name_valid(const char *name);

#endif /* MUSE_TETHER_BROWSER_PANEL_H */
