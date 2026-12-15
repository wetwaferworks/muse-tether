/* browser_panel.c - see browser_panel.h. Platform-neutral C:
 * text parsing/formatting, hit-rect geometry, and the profile
 * selection store over app/config.h. No drawing happens here;
 * the window paints the formatted lines through draw.h. */
#include "browser_panel.h"

#include <stdio.h>
#include <string.h>

#include "config.h"

void mt_browser_state_init(MtBrowserState *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
}

static void copy_line_value(char *dst, size_t dst_len, const char *val) {
    while (*val == ' ') val++;
    size_t n = strlen(val);
    while (n > 0 && (val[n - 1] == '\r' || val[n - 1] == ' ')) n--;
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, val, n);
    dst[n] = '\0';
}

int mt_browser_state_parse(const char *status_text, MtBrowserState *st) {
    if (!status_text || !st) return 0;
    mt_browser_state_init(st);
    int saw_browser = 0;
    const char *p = status_text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[MT_BROWSER_URL_MAX + 64];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = '\0';
            const char *val = colon + 1;
            if (strcmp(line, "browser") == 0) {
                saw_browser = 1;
                char v[32];
                copy_line_value(v, sizeof v, val);
                st->open = strcmp(v, "open") == 0;
            } else if (strcmp(line, "url") == 0) {
                copy_line_value(st->url, sizeof st->url, val);
                if (strcmp(st->url, "(none)") == 0) st->url[0] = '\0';
            } else if (strcmp(line, "profile") == 0) {
                copy_line_value(st->profile, sizeof st->profile, val);
                if (strcmp(st->profile, "(default)") == 0)
                    st->profile[0] = '\0';
            } else if (strcmp(line, "takeover") == 0) {
                char v[32];
                copy_line_value(v, sizeof v, val);
                st->takeover = strcmp(v, "active") == 0;
            } else if (strcmp(line, "cdp_connected") == 0) {
                char v[32];
                copy_line_value(v, sizeof v, val);
                st->cdp_connected = strcmp(v, "yes") == 0;
            } else if (strcmp(line, "downloads_root") == 0) {
                copy_line_value(st->downloads_root,
                                sizeof st->downloads_root, val);
                if (strcmp(st->downloads_root, "(not configured)") == 0)
                    st->downloads_root[0] = '\0';
            } else if (strcmp(line, "downloads_root_is_file_root") == 0) {
                char v[32];
                copy_line_value(v, sizeof v, val);
                st->downloads_is_root = strcmp(v, "yes") == 0;
            } else if (strcmp(line, "profiles_warning") == 0) {
                st->profiles_share_dir = 1;
            }
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
    return saw_browser;
}

int mt_browser_format_lines(const MtBrowserState *st,
                            char lines[][MT_BROWSER_LINE_MAX], int max) {
    if (!st || !lines || max <= 0) return 0;
    int n = 0;
    /* Display copies, truncated to fit a line before formatting
     * (the full values stay in the state; a panel line is a
     * summary, and this keeps the formatting warning-clean). */
    char url_disp[200], dl_disp[200];
    copy_line_value(url_disp, sizeof url_disp, st->url);
    copy_line_value(dl_disp, sizeof dl_disp, st->downloads_root);
    snprintf(lines[n++], MT_BROWSER_LINE_MAX, "Browser: %s",
             st->open ? "open" : "closed");
    if (n < max)
        snprintf(lines[n++], MT_BROWSER_LINE_MAX, "Page: %s",
                 st->open && st->url[0] ? url_disp : "(no page open)");
    if (n < max)
        snprintf(lines[n++], MT_BROWSER_LINE_MAX, "Profile: %s",
                 st->profile[0] ? st->profile : "(default)");
    if (n < max)
        snprintf(lines[n++], MT_BROWSER_LINE_MAX, "Control: %s",
                 st->takeover ? "user (takeover: agent paused)"
                              : "agent");
    if (n < max)
        snprintf(lines[n++], MT_BROWSER_LINE_MAX, "DevTools: %s",
                 st->cdp_connected ? "connected (CDP)"
                                   : "not connected");
    if (n < max)
        snprintf(lines[n++], MT_BROWSER_LINE_MAX, "Downloads: %s%s",
                 st->downloads_root[0] ? dl_disp
                                       : "(not configured)",
                 st->downloads_root[0] && !st->downloads_is_root
                     ? " (not a file root)" : "");
    if (n < max && st->profiles_share_dir)
        snprintf(lines[n++], MT_BROWSER_LINE_MAX,
                 "Warning: two profiles share one user-data dir");
    if (n < max)
        snprintf(lines[n++], MT_BROWSER_LINE_MAX,
                 "Page content: not shown (no embedded renderer)");
    return n;
}

/* ---------- Take over / Resume affordance ---------- */

void mt_browser_panel_init(MtBrowserPanel *p) {
    if (!p) return;
    memset(p, 0, sizeof *p);
    mt_browser_state_init(&p->state);
}

void mt_browser_panel_layout(MtBrowserPanel *p, float x, float y, float w) {
    if (!p) return;
    p->btn_w = 150.0f;
    p->btn_h = 28.0f;
    p->btn_x = x + (w > p->btn_w ? w - p->btn_w : 0.0f);
    p->btn_y = y;
}

MtBrowserClick mt_browser_panel_click(const MtBrowserPanel *p,
                                      float px, float py) {
    if (!p || p->btn_w <= 0.0f) return MT_BROWSER_CLICK_NONE;
    if (px < p->btn_x || px >= p->btn_x + p->btn_w ||
        py < p->btn_y || py >= p->btn_y + p->btn_h)
        return MT_BROWSER_CLICK_NONE;
    return p->state.takeover ? MT_BROWSER_CLICK_RESUME
                             : MT_BROWSER_CLICK_TAKEOVER;
}

/* ---------- F-12 profile selection ---------- */

int mt_browser_profile_name_valid(const char *name) {
    if (!name || !*name) return 0;
    size_t n = strlen(name);
    if (n >= MT_BROWSER_NAME_MAX) return 0;
    if (name[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return 0;
        if (c == '.' && i + 1 < n && name[i + 1] == '.') return 0;
    }
    return 1;
}

int mt_browser_profile_get_selected(char *out, size_t out_len) {
    return mt_config_get("browser_profile", out, out_len);
}

int mt_browser_profile_set_selected(const char *name) {
    if (!name) return 0;
    if (*name && !mt_browser_profile_name_valid(name)) return 0;
    return mt_config_set("browser_profile", name);
}
