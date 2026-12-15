/* test_browser.c - bench unit test for the Phase 4 browser area
 * (F-11, F-12, F-13 config, U-07 panel model, U-11 takeover).
 *
 * Exercises everything the bench honestly can:
 *  - profile name validity, lookup, and the shared-dir isolation
 *    check (F-12 pure logic)
 *  - URL validity (F-11 open's rule)
 *  - the tool layer in always-allow: status content, takeover
 *    pausing open/act, explicit resume restoring them, and the
 *    honest bench answers when no DevTools endpoint answers
 *    (unavailable / not-reached), never a fabricated page
 *  - the CDP pure helpers: the RFC 6455 Sec-WebSocket-Accept
 *    worked example (SHA-1 + base64) and endpoint resolution
 *    (the live navigate/inspect/act round trip against a real
 *    Chromium is tests/smoke-cdp.sh, through the server binary)
 *  - the tool layer in ask-first: every new subject fails closed
 *    and is recorded; a type call's text appears in neither the
 *    recorded subject, the summary, nor the result; an invalid
 *    URL is refused before the gate (nothing recorded)
 *  - the U-07 panel model: status parse, display lines, and the
 *    Take over / Resume click logic
 *  - F-12 selection storage through app/config.h in a scratch
 *    MUSE_TETHER_HOME (outside any session file)
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "../server/browser.h"
#include "../server/core.h"
#include "../server/json.h"
#include "../app/browser_panel.h"

static int g_fail = 0, g_pass = 0;
static void check(int cond, const char *label) {
    if (cond) { g_pass++; printf("PASS: %s\n", label); }
    else { g_fail++; printf("FAIL: %s\n", label); }
}
static int contains(const char *hay, const char *needle) {
    return hay && needle && strstr(hay, needle) != NULL;
}

static char g_home[512];
static char g_requests[600];

static void make_cfg(TetherConfig *cfg, PermissionMode mode) {
    memset(cfg, 0, sizeof *cfg);
    cfg->permission_mode = mode;
    snprintf(cfg->requests_path, sizeof cfg->requests_path, "%s", g_requests);
    snprintf(cfg->grants_path, sizeof cfg->grants_path, "%s/grants.txt", g_home);
    snprintf(cfg->browser_downloads_root,
             sizeof cfg->browser_downloads_root, "/tmp/dl-root");
    cfg->browser_downloads_is_root = 1;
    strcpy(cfg->browser_profiles[0].name, "work");
    strcpy(cfg->browser_profiles[0].user_data_dir, "/tmp/prof-work");
    strcpy(cfg->browser_profiles[1].name, "play");
    strcpy(cfg->browser_profiles[1].user_data_dir, "/tmp/prof-play");
    cfg->browser_profile_count = 2;
}

/* Run one browser tool with JSON args text; returns the tool's
 * return code and leaves the output in out (caller frees). */
static int call(TetherConfig *cfg, const char *name, const char *args_json,
                char **out_text, char *summary, size_t summary_len) {
    char err[128];
    Json *args = json_parse(args_json, err, sizeof err);
    StrBuf out;
    sb_init(&out);
    int rc = tether_browser_tool_call(cfg, "stdio", name, args, &out,
                                      summary, summary_len);
    *out_text = out.buf ? out.buf : strdup("");
    json_free(args);
    return rc;
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return strdup("");
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

int main(void) {
    snprintf(g_home, sizeof g_home, "/tmp/browser-test-%ld", (long)getpid());
    char cmd[700];
    snprintf(cmd, sizeof cmd, "mkdir -p %s", g_home);
    if (system(cmd) != 0) { printf("FAIL: setup\n"); return 1; }
    setenv("MUSE_TETHER_HOME", g_home, 1);
    /* Deterministic CDP state for the non-live sections: a dead
     * endpoint, so open/act reach their honest no-endpoint
     * answers even on a bench where a browser happens to be
     * listening on the default port. */
    setenv("MUSE_TETHER_CDP_ADDR", "127.0.0.1:9", 1);
    snprintf(g_requests, sizeof g_requests, "%s/permission-requests.log", g_home);

    /* ---- F-12 pure logic ---- */
    check(tether_browser_profile_name_valid("work"), "F-12 name: simple ok");
    check(tether_browser_profile_name_valid("a.b-c_d2"), "F-12 name: charset ok");
    check(!tether_browser_profile_name_valid(""), "F-12 name: empty refused");
    check(!tether_browser_profile_name_valid("../etc"), "F-12 name: path refused");
    check(!tether_browser_profile_name_valid("a..b"), "F-12 name: dotdot refused");
    check(!tether_browser_profile_name_valid(".hidden"), "F-12 name: leading dot refused");
    check(!tether_browser_profile_name_valid("a/b"), "F-12 name: slash refused");
    check(!tether_browser_profile_name_valid("a b"), "F-12 name: space refused");

    TetherConfig cfg;
    make_cfg(&cfg, PERM_ALWAYS_ALLOW);
    const TetherBrowserProfile *p = tether_browser_find_profile(&cfg, "work");
    check(p && strcmp(p->user_data_dir, "/tmp/prof-work") == 0,
          "F-12 lookup resolves a configured profile");
    check(tether_browser_find_profile(&cfg, "nope") == NULL,
          "F-12 lookup: unknown name resolves to NULL");
    check(tether_browser_find_profile(&cfg, "../work") == NULL,
          "F-12 lookup: invalid name never resolves");
    check(!tether_browser_profiles_share_dir(&cfg),
          "F-12 distinct dirs: no isolation warning");
    strcpy(cfg.browser_profiles[1].user_data_dir, "/tmp/prof-work");
    check(tether_browser_profiles_share_dir(&cfg),
          "F-12 shared dir is detected as an isolation error");
    strcpy(cfg.browser_profiles[1].user_data_dir, "/tmp/prof-play");

    /* ---- F-11 URL rule ---- */
    check(tether_browser_url_valid("https://example.com/x?y=1"), "URL: https ok");
    check(tether_browser_url_valid("http://a.b"), "URL: http ok");
    check(!tether_browser_url_valid("file:///etc/passwd"), "URL: file refused");
    check(!tether_browser_url_valid("https://"), "URL: host required");
    check(!tether_browser_url_valid("https://exa mple.com"), "URL: space refused");
    check(!tether_browser_url_valid("javascript:alert(1)"), "URL: javascript refused");
    check(!tether_browser_url_valid("https://a.b/\"x\""), "URL: quote refused");

    /* ---- CDP pure helpers ---- */
    {
        char acc[64];
        check(tether_browser_ws_accept("dGhlIHNhbXBsZSBub25jZQ==",
                                       acc, sizeof acc) == 1 &&
              strcmp(acc, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0,
              "CDP ws accept matches the RFC 6455 worked example");
        char host[128];
        int port = 0;
        tether_browser_cdp_addr(host, sizeof host, &port);
        check(strcmp(host, "127.0.0.1") == 0 && port == 9,
              "CDP addr: MUSE_TETHER_CDP_ADDR host:port resolves");
        setenv("MUSE_TETHER_CDP_ADDR", "example.local", 1);
        tether_browser_cdp_addr(host, sizeof host, &port);
        check(strcmp(host, "example.local") == 0 && port == 9222,
              "CDP addr: a bare host keeps the default port");
        unsetenv("MUSE_TETHER_CDP_ADDR");
        setenv("MUSE_TETHER_CDP_PORT", "19333", 1);
        tether_browser_cdp_addr(host, sizeof host, &port);
        check(strcmp(host, "127.0.0.1") == 0 && port == 19333,
              "CDP addr: MUSE_TETHER_CDP_PORT overrides the port");
        unsetenv("MUSE_TETHER_CDP_PORT");
        tether_browser_cdp_addr(host, sizeof host, &port);
        check(strcmp(host, "127.0.0.1") == 0 && port == 9222,
              "CDP addr: defaults are 127.0.0.1:9222");
        setenv("MUSE_TETHER_CDP_ADDR", "127.0.0.1:9", 1);
    }

    /* ---- tool layer, always-allow ---- */
    tether_browser_reset_state();
    char *out = NULL, summary[512];
    int rc = call(&cfg, "browser_status", "{}", &out, summary, sizeof summary);
    check(rc == 0, "browser_status succeeds under always-allow");
    check(contains(out, "browser: closed"), "status: closed before any open");
    check(contains(out, "downloads_root: /tmp/dl-root"), "F-13 status names the downloads root");
    check(contains(out, "downloads_root_is_file_root: yes"), "F-13 status: root joined file roots");
    check(contains(out, "profile.work: /tmp/prof-work"), "F-12 status lists profiles");
    check(contains(out, "actuation: devtools-cdp"), "status names the CDP actuation layer");
    check(contains(out, "cdp_endpoint: 127.0.0.1:9"), "status names the configured CDP endpoint");
    check(contains(out, "cdp_connected: no"), "status: no CDP session before any open");
    free(out);

    rc = call(&cfg, "browser_open",
              "{\"url\":\"https://example.com\"}", &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "unavailable on this machine"),
          "F-11 open on the bench: honest unavailable, no fabricated page");
    free(out);

    rc = call(&cfg, "browser_open",
              "{\"url\":\"https://example.com\",\"profile\":\"ghost\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "no browser profile named 'ghost'"),
          "F-12 open with an unknown profile is refused plainly");
    free(out);

    /* U-11 takeover: pause, refusals, explicit resume. */
    rc = call(&cfg, "browser_takeover", "{\"action\":\"takeover\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && tether_browser_takeover_active(),
          "U-11 takeover sets the paused state");
    free(out);
    rc = call(&cfg, "browser_open", "{\"url\":\"https://example.com\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "taken over browser control"),
          "U-11 open refuses while the user has control");
    free(out);
    rc = call(&cfg, "browser_act",
              "{\"action\":\"click\",\"selector\":\"#login\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "taken over browser control"),
          "U-11 act refuses while the user has control");
    free(out);
    rc = call(&cfg, "browser_status", "{}", &out, summary, sizeof summary);
    check(rc == 0 && contains(out, "takeover: active"),
          "U-11 status still answers during takeover and shows it");
    free(out);
    rc = call(&cfg, "browser_takeover", "{\"action\":\"resume\"}",
              &out, summary, sizeof summary);
    check(rc == 0 && !tether_browser_takeover_active(),
          "U-11 explicit resume clears the paused state");
    free(out);
    rc = call(&cfg, "browser_act",
              "{\"action\":\"click\",\"selector\":\"#login\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "no DevTools endpoint answered"),
          "F-11 act after resume, dead endpoint: honest refusal, no action claimed");
    free(out);
    rc = call(&cfg, "browser_inspect", "{}", &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "no page has been opened"),
          "F-11 inspect with no open page says so");
    free(out);
    check(tether_browser_tool_call(&cfg, "stdio", "not_a_tool", NULL,
                                   &(StrBuf){0}, summary, sizeof summary) == -1,
          "unknown tool name returns -1 for the coordinator's dispatch");

    /* ---- tool layer, ask-first: subjects fail closed ---- */
    remove(g_requests);
    TetherConfig ask;
    make_cfg(&ask, PERM_ASK_FIRST);
    tether_browser_reset_state();
    rc = call(&ask, "browser_status", "{}", &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "Permission not granted"),
          "ask-first: browser_status fails closed");
    free(out);
    rc = call(&ask, "browser_open", "{\"url\":\"https://example.com\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "Subject: browser_open https://example.com"),
          "ask-first: browser_open subject carries the URL");
    free(out);
    const char *secret = "hunter2-secret-text";
    char type_args[256];
    snprintf(type_args, sizeof type_args,
             "{\"action\":\"type\",\"selector\":\"#pw\",\"text\":\"%s\"}", secret);
    rc = call(&ask, "browser_act", type_args, &out, summary, sizeof summary);
    check(rc == 1, "ask-first: browser_act type fails closed");
    check(!contains(out, secret) && !contains(summary, secret),
          "type text is in neither the result nor the summary");
    check(contains(summary, "browser_act_type #pw (19 bytes)"),
          "type summary carries selector and byte count only");
    free(out);
    char *req = read_all(g_requests);
    check(contains(req, "browser_status"), "subject recorded: browser_status");
    check(contains(req, "browser_open https://example.com"),
          "subject recorded: browser_open with URL");
    check(contains(req, "browser_act_type #pw (19 bytes)"),
          "subject recorded: browser_act_type with byte count");
    check(!contains(req, secret), "recorded subjects never carry typed text");

    /* An invalid URL is refused before the gate: nothing new recorded. */
    remove(g_requests);
    rc = call(&ask, "browser_open", "{\"url\":\"file:///etc/passwd\"}",
              &out, summary, sizeof summary);
    check(rc == 1 && contains(out, "not an openable URL"),
          "invalid URL refused plainly");
    free(out);
    req = read_all(g_requests);
    check(!contains(req, "browser_open"), "invalid URL never reaches the gate");

    /* ---- U-07 panel model ---- */
    tether_browser_reset_state();
    rc = call(&cfg, "browser_status", "{}", &out, summary, sizeof summary);
    MtBrowserState st;
    check(mt_browser_state_parse(out, &st) == 1, "U-07 parse sees the status");
    check(st.open == 0 && st.takeover == 0, "U-07 parse: closed, agent control");
    check(strcmp(st.downloads_root, "/tmp/dl-root") == 0 && st.downloads_is_root,
          "U-07 parse: downloads root carried");
    char lines[MT_BROWSER_MAX_LINES][MT_BROWSER_LINE_MAX];
    int n = mt_browser_format_lines(&st, lines, MT_BROWSER_MAX_LINES);
    check(n >= 5, "U-07 format produces the state lines");
    check(contains(lines[0], "Browser: closed"), "U-07 line: browser state");
    int saw_content_note = 0;
    for (int i = 0; i < n; i++)
        if (contains(lines[i], "no embedded renderer")) saw_content_note = 1;
    check(saw_content_note, "U-07 panel states it shows state, not a web view");
    free(out);

    /* U-07 parse of the CDP connection line. */
    {
        MtBrowserState st2;
        check(mt_browser_state_parse(
                  "browser: open\nurl: http://a.b/\nprofile: (default)\n"
                  "takeover: inactive\ncdp_connected: yes\n"
                  "downloads_root: /tmp/dl-root\n"
                  "downloads_root_is_file_root: yes\n", &st2) == 1 &&
              st2.cdp_connected == 1,
              "U-07 parse carries the CDP connection state");
        char lines2[MT_BROWSER_MAX_LINES][MT_BROWSER_LINE_MAX];
        int n2 = mt_browser_format_lines(&st2, lines2, MT_BROWSER_MAX_LINES);
        int saw_cdp = 0;
        for (int i = 0; i < n2; i++)
            if (contains(lines2[i], "DevTools: connected (CDP)")) saw_cdp = 1;
        check(saw_cdp, "U-07 format shows the live DevTools session");
    }

    MtBrowserPanel panel;
    mt_browser_panel_init(&panel);
    panel.state = st;
    mt_browser_panel_layout(&panel, 0, 0, 800);
    check(mt_browser_panel_click(&panel, panel.btn_x + 5, panel.btn_y + 5)
              == MT_BROWSER_CLICK_TAKEOVER,
          "U-07 click on the button asks for takeover");
    check(mt_browser_panel_click(&panel, 1, 100) == MT_BROWSER_CLICK_NONE,
          "U-07 click outside the button is NONE");
    panel.state.takeover = 1;
    check(mt_browser_panel_click(&panel, panel.btn_x + 5, panel.btn_y + 5)
              == MT_BROWSER_CLICK_RESUME,
          "U-07 click during takeover asks for resume");

    /* ---- F-12 selection storage (app config, scratch home) ---- */
    char sel[64];
    check(mt_browser_profile_set_selected("work") == 1, "F-12 selection stores");
    check(mt_browser_profile_get_selected(sel, sizeof sel) == 1 &&
          strcmp(sel, "work") == 0, "F-12 selection reads back (survives as config)");
    check(mt_browser_profile_set_selected("../evil") == 0,
          "F-12 selection refuses an invalid name and writes nothing");
    check(mt_browser_profile_get_selected(sel, sizeof sel) == 1 &&
          strcmp(sel, "work") == 0, "F-12 refused write left the selection intact");
    check(mt_browser_profile_set_selected("") == 1 &&
          mt_browser_profile_get_selected(sel, sizeof sel) == 0,
          "F-12 selection clears back to the default profile");

    snprintf(cmd, sizeof cmd, "rm -rf %s", g_home);
    if (system(cmd) != 0) printf("note: scratch home left at %s\n", g_home);
    printf("test_browser: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
