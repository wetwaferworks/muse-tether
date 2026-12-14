/* account.h - Phase 4 U-15: the tether status popover.
 *
 * OpenBot's account popover carries identity plus update
 * controls. The Tether has no account (feature map F-37/F-44:
 * declined), so this popover carries what is true here instead:
 * who is on the other end of the tether (the tether server and
 * the configured agent, by the names they actually reported),
 * the connection state, the server permission mode, and the
 * self-update state with its controls (Check for updates /
 * Update now), reusing app/update.h's two-step flow through the
 * window's existing click handler. Nothing here invents an
 * account, a sign-in state, or an update state: fields the app
 * does not know are shown as not known, in plain words.
 *
 * The surface follows the settings/panels discipline: an explicit
 * state struct, paint through draw.h, colors from palette.h,
 * hit regions stored by paint and tested by click. Update button
 * clicks return an action for the window to run through its
 * existing on_update_click() path; this module never starts an
 * update itself.
 */
#ifndef MUSE_TETHER_ACCOUNT_H
#define MUSE_TETHER_ACCOUNT_H

#include "draw.h"

/* Update states, mirroring what the window knows from update.h
 * outcomes; UNKNOWN is the honest state before any check. */
enum {
    MT_UPDATE_STATE_UNKNOWN = 0,  /* no check has run yet */
    MT_UPDATE_STATE_CHECKING,
    MT_UPDATE_STATE_UP_TO_DATE,
    MT_UPDATE_STATE_BEHIND,       /* check found one; Update now applies */
    MT_UPDATE_STATE_APPLYING,
    MT_UPDATE_STATE_FAILED
};

typedef struct {
    int tstate;              /* 0 idle, 1 connecting, 2 connected */
    char server_name[128];   /* as reported by the server, "" if none */
    char server_version[64];
    char agent_command[256]; /* configured agent command, "" if none */
    char permission_mode[32];/* server mode as displayed, "" if unknown */
    int update_state;        /* MT_UPDATE_STATE_* */
    /* Hit regions from the most recent paint. */
    float check_x, check_y, check_w, check_h;
    float apply_x, apply_y, apply_w, apply_h;
    int hover_check, hover_apply;
} MtAccountPopover;

enum {
    MT_ACCOUNT_CLICK_NONE = 0,
    MT_ACCOUNT_CLICK_CHECK,  /* run the side-effect-free check */
    MT_ACCOUNT_CLICK_APPLY   /* apply a known-behind update */
};

/* One plain-language line for an update state ("" never returned;
 * UNKNOWN says no check has run yet). */
const char *mt_account_update_text(int update_state);
/* One plain-language line for a connection state. */
void mt_account_connection_text(const MtAccountPopover *p,
                                char *out, unsigned long out_len);

/* Paint the popover card at (x, y, w). Returns the height used. */
float mt_account_paint(MtDraw *d, MtAccountPopover *p,
                       float x, float y, float w);
/* Click in the same coordinates as the last paint. Apply is only
 * returned in the BEHIND state; Check is not returned while a
 * check or apply is already running. */
int mt_account_click(const MtAccountPopover *p, float px, float py);

#endif
