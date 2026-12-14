/* account.c - see account.h. Platform-neutral draw.h code. */
#include "account.h"
#include "palette.h"
#include <stdio.h>
#include <string.h>

const char *mt_account_update_text(int s) {
    switch (s) {
        case MT_UPDATE_STATE_CHECKING: return "Checking for updates...";
        case MT_UPDATE_STATE_UP_TO_DATE: return "Up to date at the last check.";
        case MT_UPDATE_STATE_BEHIND: return "An update is ready. Update now applies it; the app rebuilds and relaunches itself.";
        case MT_UPDATE_STATE_APPLYING: return "Applying the update...";
        case MT_UPDATE_STATE_FAILED: return "The last update step did not finish; this version is still running. The journal and the update messages in Chat say what happened.";
        default: return "No update check has run yet in this session.";
    }
}

void mt_account_connection_text(const MtAccountPopover *p, char *out, unsigned long out_len) {
    if (!out || !out_len) return;
    if (!p) { snprintf(out, out_len, "Not connected."); return; }
    if (p->tstate == 2) {
        if (p->server_name[0])
            snprintf(out, out_len, "Connected to %s %s on this machine.",
                     p->server_name, p->server_version);
        else
            snprintf(out, out_len, "Connected to the tether server on this machine.");
    } else if (p->tstate == 1) {
        snprintf(out, out_len, "Connecting...");
    } else {
        snprintf(out, out_len, "Not connected. Nothing reaches this machine until you press Connect.");
    }
}

static int in_rect(float px, float py, float x, float y, float w, float h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

int mt_account_click(const MtAccountPopover *p, float px, float py) {
    if (!p) return MT_ACCOUNT_CLICK_NONE;
    if (p->update_state == MT_UPDATE_STATE_BEHIND &&
        in_rect(px, py, p->apply_x, p->apply_y, p->apply_w, p->apply_h))
        return MT_ACCOUNT_CLICK_APPLY;
    if (p->update_state != MT_UPDATE_STATE_CHECKING &&
        p->update_state != MT_UPDATE_STATE_APPLYING &&
        in_rect(px, py, p->check_x, p->check_y, p->check_w, p->check_h))
        return MT_ACCOUNT_CLICK_CHECK;
    return MT_ACCOUNT_CLICK_NONE;
}

float mt_account_paint(MtDraw *d, MtAccountPopover *p, float x, float y, float w) {
    if (!d || !p) return 0.0f;
    char line[512];
    /* Measure first so the card fill lands behind the text. */
    char conn[512], agent[512], perm[256], upd[512];
    mt_account_connection_text(p, conn, sizeof conn);
    if (p->agent_command[0])
        snprintf(agent, sizeof agent, "Agent on this end: %s", p->agent_command);
    else
        snprintf(agent, sizeof agent, "Agent on this end: none configured yet (Settings names the remedy).");
    if (p->permission_mode[0])
        snprintf(perm, sizeof perm, "Permission mode (server): %s", p->permission_mode);
    else
        snprintf(perm, sizeof perm, "Permission mode (server): not known yet.");
    snprintf(upd, sizeof upd, "%s", mt_account_update_text(p->update_state));
    float tw = w - 24.0f;
    float h_conn = mt_measure_text(d, conn, tw, 12.0f, 0); if (h_conn < 15.0f) h_conn = 15.0f;
    float h_agent = mt_measure_text(d, agent, tw, 12.0f, 0); if (h_agent < 15.0f) h_agent = 15.0f;
    float h_upd = mt_measure_text(d, upd, tw, 12.0f, 0); if (h_upd < 15.0f) h_upd = 15.0f;
    float total = 12.0f + 20.0f + h_conn + 4.0f + h_agent + 4.0f + 16.0f + 8.0f
                + 18.0f + h_upd + 8.0f + 30.0f + 12.0f;
    mt_draw_fill_round_rect(d, x, y, w, total, 10.0f, MT_PAL_SURFACE_RAISED);
    mt_draw_stroke_round_rect(d, x, y, w, total, 10.0f, MT_PAL_BORDER, 1.0f);
    float cy = y + 12.0f;
    mt_draw_text(d, "TETHER STATUS", x + 12.0f, cy, tw, 16.0f, 11.0f, MT_PAL_ACCENT, 1);
    cy += 20.0f;
    mt_draw_text(d, conn, x + 12.0f, cy, tw, h_conn + 2.0f, 12.0f, MT_PAL_TEXT, 0);
    cy += h_conn + 4.0f;
    mt_draw_text(d, agent, x + 12.0f, cy, tw, h_agent + 2.0f, 12.0f, MT_PAL_TEXT_DIM, 0);
    cy += h_agent + 4.0f;
    mt_draw_text(d, perm, x + 12.0f, cy, tw, 16.0f, 12.0f, MT_PAL_TEXT_DIM, 0);
    cy += 24.0f;
    mt_draw_text(d, "UPDATES", x + 12.0f, cy, tw, 16.0f, 11.0f, MT_PAL_TEXT_DIM, 1);
    cy += 18.0f;
    mt_draw_text(d, upd, x + 12.0f, cy, tw, h_upd + 2.0f, 12.0f, MT_PAL_TEXT, 0);
    cy += h_upd + 8.0f;
    /* Buttons: Check always (disabled-looking while busy), Apply
     * only drawn active in the BEHIND state. */
    int busy = p->update_state == MT_UPDATE_STATE_CHECKING ||
               p->update_state == MT_UPDATE_STATE_APPLYING;
    p->check_x = x + 12.0f; p->check_y = cy; p->check_w = 150.0f; p->check_h = 30.0f;
    mt_draw_fill_round_rect(d, p->check_x, cy, 150.0f, 30.0f, 8.0f,
                            (p->hover_check && !busy) ? MT_PAL_HOVER : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, p->check_x, cy, 150.0f, 30.0f, 8.0f, MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, "Check for updates", p->check_x + 14.0f, cy + 7.0f, 130.0f, 16.0f,
                 12.0f, busy ? MT_PAL_TEXT_DIM : MT_PAL_TEXT, 0);
    p->apply_x = x + 174.0f; p->apply_y = cy; p->apply_w = 120.0f; p->apply_h = 30.0f;
    if (p->update_state == MT_UPDATE_STATE_BEHIND) {
        mt_draw_fill_round_rect(d, p->apply_x, cy, 120.0f, 30.0f, 8.0f,
                                p->hover_apply ? MT_PAL_ACCENT_HOVER : MT_PAL_ACCENT);
        mt_draw_text(d, "Update now", p->apply_x + 24.0f, cy + 7.0f, 90.0f, 16.0f,
                     12.0f, MT_PAL_ON_ACCENT, 1);
    }
    (void)line;
    return total;
}
