/* browser.h - Muse Tether browser tools (Phase 4,
 * docs/OPENBOT-FEATURE-MAP.md rows F-11, F-12, F-13, and the
 * takeover half of U-11; design in
 * docs/integration-phase4-browser.md).
 *
 * Five tools reach the workstation's own browser; the Tether
 * grows no embedded renderer and the pure-C rule stands:
 *   browser_open     {url, profile?}  launch/open a page
 *   browser_status   {}               the Tether-side page state
 *   browser_inspect  {}               page content (see below)
 *   browser_act      {action, ...}    navigate | click | type
 *   browser_takeover {action}         takeover | resume (U-11)
 *
 * Every action class is its own gate subject (see browser.c).
 * A user takeover pauses agent browser control; resumption is
 * explicit (the gated resume only).
 *
 * Honest scope, stated in the header so no caller over-reads it:
 * actuation is the Chrome DevTools Protocol over a hand-rolled
 * WebSocket client in browser.c (RFC 6455 + FIPS 180-1 SHA-1,
 * written from the public specs). The endpoint is a
 * Chromium-family browser on the same machine: one the Tether
 * launched (browser_open's Windows launch is a direct argv
 * process creation, no shell, and now carries
 * --remote-debugging-port plus the profile's --user-data-dir)
 * or one the owner started with --remote-debugging-port.
 * browser_inspect reads the live page (title, final URL, text
 * excerpt, interactive elements); browser_act navigates, clicks
 * a selector, and types into a focused element. When no
 * endpoint answers, every tool says so plainly and takes no
 * action. Nothing here fabricates a page, a title, or a result.
 *
 * Wiring: this file deliberately does NOT edit server/tools.c.
 * tether_browser_register() and TETHER_BROWSER_TOOLS_JSON are
 * the registration surface; docs/integration-phase4-browser.md
 * section 6 carries the exact tools.c snippet. */
#ifndef MUSE_TETHER_BROWSER_H
#define MUSE_TETHER_BROWSER_H

#include "core.h"
#include "json.h"

/* Registration entry point for the coordinator's tools.c wiring.
 * Returns the number of browser tools (5). */
int tether_browser_register(void);

/* The tools/list fragment for the five browser tools: a JSON
 * array (same shape as TETHER_TOOLS_JSON). */
extern const char TETHER_BROWSER_TOOLS_JSON[];

/* Run one browser tool by name. Same contract as
 * tether_tool_call: 0 success, 1 error, -1 when the name is not
 * a browser tool. summary receives the one-line journal summary
 * (URLs and counts only; typed text is never summarized). */
int tether_browser_tool_call(TetherConfig *cfg, const char *origin,
                             const char *name, const Json *args,
                             StrBuf *out,
                             char *summary, size_t summary_len);

/* ---------- pure helpers (natively unit-tested) ---------- */

/* 1 when name is a valid profile name: 1..63 chars of letters,
 * digits, '-', '_', '.', not starting with '.' and containing
 * no "..". A valid name can never be a path. */
int tether_browser_profile_name_valid(const char *name);

/* The configured profile with this name, or NULL. Invalid names
 * never resolve. */
const TetherBrowserProfile *tether_browser_find_profile(
    const TetherConfig *cfg, const char *name);

/* 1 when two configured profiles name the same user-data dir
 * (compared as written): an isolation error the owner must fix;
 * browser_status reports it. */
int tether_browser_profiles_share_dir(const TetherConfig *cfg);

/* 1 when url may be opened: an http:// or https:// URL with a
 * non-empty host part and no spaces, quotes, or control
 * characters (it reaches a process command line, never a shell,
 * and these characters have no place in one). */
int tether_browser_url_valid(const char *url);

/* ---------- CDP helpers (natively unit-tested) ---------- */

/* Sec-WebSocket-Accept for a client key: base64 of SHA-1(key +
 * the RFC 6455 GUID), written into out (needs >= 29 bytes).
 * Returns 1 on success. The RFC's worked example is the unit
 * test's vector. */
int tether_browser_ws_accept(const char *key_b64,
                             char *out, size_t out_len);

/* Resolve the DevTools endpoint the CDP layer dials: default
 * 127.0.0.1:9222, overridden by MUSE_TETHER_CDP_PORT and then
 * MUSE_TETHER_CDP_ADDR ("host:port" or a bare host). */
void tether_browser_cdp_addr(char *host, size_t host_len, int *port);

/* Takeover state (U-11): 1 while a user takeover pauses agent
 * browser control. Set/cleared only through the gated
 * browser_takeover tool in product use; the setter is exposed
 * for the bench tests. */
int tether_browser_takeover_active(void);
void tether_browser_set_takeover(int active);

/* Reset all Tether-side browser state (open page, profile,
 * takeover). For the bench tests; product code has one state
 * per server process and never resets it. */
void tether_browser_reset_state(void);

#endif /* MUSE_TETHER_BROWSER_H */
