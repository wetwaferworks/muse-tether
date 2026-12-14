/* browser.c - see browser.h and
 * docs/integration-phase4-browser.md (the design section is
 * normative for what is and is not claimed here).
 *
 * Gate subjects (grants.txt patterns match these, exact or with
 * a trailing '*' prefix, per server/core.c):
 *   browser_status                    "browser_status"
 *   browser_open                      "browser_open <url>"
 *   browser_inspect                   "browser_inspect"
 *   browser_act navigate              "browser_act_navigate <url>"
 *   browser_act click                 "browser_act_click <selector>"
 *   browser_act type                  "browser_act_type <selector> (<n> bytes)"
 *   browser_takeover takeover         "browser_takeover"
 *   browser_takeover resume           "browser_resume"
 * Typed text never appears in a subject, a summary, or a result:
 * only its byte count (the clipboard_write discipline).
 *
 * Order of operations for every tool: build the subject, check
 * the gate, check takeover, then act (systools.c's shape). */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "browser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ---------------- Tether-side page state ----------------
 * What the Tether itself knows: the page it opened, under which
 * profile, and whether the user has taken control. Page content
 * is never part of this state (the CDP layer that could read it
 * is not landed; see browser_inspect). */
static int g_open;
static char g_url[TETHER_PATH_MAX];
static char g_profile[TETHER_PROFILE_NAME_MAX];
static int g_takeover;

void tether_browser_reset_state(void) {
    g_open = 0;
    g_url[0] = '\0';
    g_profile[0] = '\0';
    g_takeover = 0;
}

int tether_browser_takeover_active(void) { return g_takeover; }
void tether_browser_set_takeover(int active) { g_takeover = active ? 1 : 0; }

/* ---------------- pure helpers ---------------- */

int tether_browser_profile_name_valid(const char *name) {
    if (!name || !*name) return 0;
    size_t n = strlen(name);
    if (n >= TETHER_PROFILE_NAME_MAX) return 0;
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

const TetherBrowserProfile *tether_browser_find_profile(
    const TetherConfig *cfg, const char *name) {
    if (!cfg || !tether_browser_profile_name_valid(name)) return NULL;
    for (int i = 0; i < cfg->browser_profile_count; i++)
        if (strcmp(cfg->browser_profiles[i].name, name) == 0 &&
            cfg->browser_profiles[i].user_data_dir[0])
            return &cfg->browser_profiles[i];
    return NULL;
}

int tether_browser_profiles_share_dir(const TetherConfig *cfg) {
    if (!cfg) return 0;
    for (int i = 0; i < cfg->browser_profile_count; i++)
        for (int j = i + 1; j < cfg->browser_profile_count; j++)
            if (cfg->browser_profiles[i].user_data_dir[0] &&
                strcmp(cfg->browser_profiles[i].user_data_dir,
                       cfg->browser_profiles[j].user_data_dir) == 0)
                return 1;
    return 0;
}

int tether_browser_url_valid(const char *url) {
    if (!url) return 0;
    size_t host_at;
    if (strncmp(url, "http://", 7) == 0) host_at = 7;
    else if (strncmp(url, "https://", 8) == 0) host_at = 8;
    else return 0;
    if (!url[host_at] || url[host_at] == '/' || url[host_at] == '?')
        return 0;
    for (const char *p = url; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= ' ' || c == '"' || c == '\'' || c == '`') return 0;
    }
    return 1;
}

/* ---------------- gate + takeover ---------------- */

static int gate_or_explain(TetherConfig *cfg, const char *origin,
                           const char *subject, StrBuf *out) {
    if (tether_permission_check_from(cfg, origin, subject)) return 1;
    sb_printf(out,
              "Permission not granted. Muse Tether is in ask-first mode and no "
              "grant pattern in grants.txt matches this call's subject. The "
              "request has been recorded in permission-requests.log in the "
              "Muse Tether data directory. The machine's owner can allow it "
              "once from the app, or allow it forever by adding a matching "
              "pattern to grants.txt.\n"
              "Subject: %s", subject);
    return 0;
}

static int takeover_or_explain(const char *tool, StrBuf *out) {
    if (!g_takeover) return 1;
    sb_printf(out,
              "%s: the user has taken over browser control (U-11). Agent "
              "browser control is paused until the user resumes it with "
              "browser_takeover {\"action\":\"resume\"}. No browser action "
              "was taken.", tool);
    return 0;
}

#ifndef _WIN32
static int unavailable(StrBuf *out, const char *tool) {
    sb_printf(out,
              "%s: unavailable on this machine (no Windows desktop "
              "session). This tool works against the workstation's "
              "browser on Windows; this machine has none, and no "
              "result was fabricated.", tool);
    return 1;
}
#endif

/* ---------------- browser_status ---------------- */

static int tool_status(TetherConfig *cfg, const char *origin,
                       StrBuf *out, char *summary, size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "browser_status");
    if (!gate_or_explain(cfg, origin, "browser_status", out)) return 1;
    sb_puts(out, g_open ? "browser: open\n" : "browser: closed\n");
    sb_printf(out, "url: %s\n", g_open ? g_url : "(none)");
    sb_printf(out, "profile: %s\n",
              g_open && g_profile[0] ? g_profile : "(default)");
    sb_printf(out, "takeover: %s\n", g_takeover ? "active" : "inactive");
    sb_printf(out, "downloads_root: %s\n",
              cfg->browser_downloads_root[0]
                  ? cfg->browser_downloads_root : "(not configured)");
    sb_printf(out, "downloads_root_is_file_root: %s\n",
              cfg->browser_downloads_is_root ? "yes" : "no");
    sb_printf(out, "browser_exe: %s\n",
              cfg->browser_exe[0] ? cfg->browser_exe : "(system default)");
    if (cfg->browser_profile_count == 0) {
        sb_puts(out, "profiles: (none configured)\n");
    } else {
        for (int i = 0; i < cfg->browser_profile_count; i++)
            sb_printf(out, "profile.%s: %s\n",
                      cfg->browser_profiles[i].name,
                      cfg->browser_profiles[i].user_data_dir);
    }
    if (tether_browser_profiles_share_dir(cfg))
        sb_puts(out, "profiles_warning: two profiles name the same "
                     "user-data dir; their storage is NOT isolated "
                     "until the owner gives them different dirs\n");
    sb_puts(out, "actuation: devtools-not-landed (browser_inspect and "
                 "browser_act report unavailable; see "
                 "docs/integration-phase4-browser.md)\n");
    return 0;
}

/* ---------------- browser_open (F-11, F-12) ---------------- */

static int tool_open(TetherConfig *cfg, const char *origin,
                     const Json *args, StrBuf *out,
                     char *summary, size_t summary_len) {
    const char *url = json_get_string(args, "url", NULL);
    const char *profile_name = json_get_string(args, "profile", NULL);
    if (!url || !*url) {
        sb_puts(out, "browser_open: missing required argument 'url'.");
        return 1;
    }
    if (summary) {
        char one[TETHER_PATH_MAX];
        tether_oneline(one, sizeof one, url, 300);
        snprintf(summary, summary_len, "browser_open %s", one);
    }
    if (!tether_browser_url_valid(url)) {
        sb_printf(out,
                  "browser_open: '%s' is not an openable URL. Only "
                  "http:// and https:// URLs with a host, and no "
                  "spaces or quotes, are opened.", url);
        return 1;
    }
    char subject[TETHER_PATH_MAX + 32];
    {
        char one[TETHER_PATH_MAX];
        tether_oneline(one, sizeof one, url, 300);
        snprintf(subject, sizeof subject, "browser_open %s", one);
    }
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (!takeover_or_explain("browser_open", out)) return 1;

    const TetherBrowserProfile *profile = NULL;
    if (profile_name && *profile_name) {
        profile = tether_browser_find_profile(cfg, profile_name);
        if (!profile) {
            sb_printf(out,
                      "browser_open: no browser profile named '%s' is "
                      "configured. Profiles are browser_profile.<name> "
                      "lines in tether.conf.", profile_name);
            return 1;
        }
    }

#ifndef _WIN32
    (void)profile;
    return unavailable(out, "browser_open");
#else
    /* Windows launch: a direct process creation, never a shell.
     * With a configured browser_exe the profile's user-data dir
     * is passed as its own argument token; without one, the
     * system URL handler is asked through rundll32 and the
     * profile cannot be applied (stated in the result, not
     * hidden). */
    char cmd[TETHER_PATH_MAX * 2 + 128];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    memset(&pi, 0, sizeof pi);
    BOOL ok;
    if (cfg->browser_exe[0]) {
        if (profile)
            snprintf(cmd, sizeof cmd, "\"%s\" --user-data-dir=\"%s\" \"%s\"",
                     cfg->browser_exe, profile->user_data_dir, url);
        else
            snprintf(cmd, sizeof cmd, "\"%s\" \"%s\"", cfg->browser_exe, url);
        ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL,
                            &si, &pi);
    } else {
        snprintf(cmd, sizeof cmd,
                 "rundll32.exe url.dll,FileProtocolHandler \"%s\"", url);
        ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL,
                            &si, &pi);
    }
    if (!ok) {
        sb_printf(out,
                  "browser_open: the browser could not be started "
                  "(Windows error %lu). No page was opened.",
                  (unsigned long)GetLastError());
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    g_open = 1;
    snprintf(g_url, sizeof g_url, "%s", url);
    snprintf(g_profile, sizeof g_profile, "%s",
             profile ? profile->name : "");
    if (profile) {
        sb_printf(out, "browser_open: opened %s under profile '%s'.\n",
                  url, profile->name);
    } else if (cfg->browser_exe[0]) {
        sb_printf(out, "browser_open: opened %s (default profile).\n", url);
    } else {
        sb_printf(out,
                  "browser_open: asked the system browser to open %s. No "
                  "browser_exe is configured, so no named profile was "
                  "applied.\n", url);
    }
    return 0;
#endif
}

/* ---------------- browser_inspect / browser_act ----------------
 * The DevTools (CDP) actuation layer is not landed (design
 * section 2). Both tools run their full gate + takeover
 * discipline, then say so plainly, on every platform. */

static int tool_inspect(TetherConfig *cfg, const char *origin,
                        StrBuf *out, char *summary, size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "browser_inspect");
    if (!gate_or_explain(cfg, origin, "browser_inspect", out)) return 1;
    if (!takeover_or_explain("browser_inspect", out)) return 1;
    if (!g_open) {
        sb_puts(out, "browser_inspect: no page has been opened through "
                     "the Tether in this server session.");
        return 1;
    }
    sb_printf(out,
              "browser_inspect: page content inspection is not available: "
              "the DevTools actuation layer is not landed (see "
              "docs/integration-phase4-browser.md). The Tether knows the "
              "open page is %s; it will not fabricate its content.", g_url);
    return 1;
}

static int tool_act(TetherConfig *cfg, const char *origin,
                    const Json *args, StrBuf *out,
                    char *summary, size_t summary_len) {
    const char *action = json_get_string(args, "action", NULL);
    if (!action || !*action) {
        sb_puts(out, "browser_act: missing required argument 'action' "
                     "(navigate, click, or type).");
        return 1;
    }
    char subject[TETHER_PATH_MAX + 64];
    if (strcmp(action, "navigate") == 0) {
        const char *url = json_get_string(args, "url", NULL);
        if (!url || !tether_browser_url_valid(url)) {
            sb_puts(out, "browser_act: navigate needs a valid http(s) "
                         "'url' (browser_open's rule).");
            return 1;
        }
        char one[TETHER_PATH_MAX];
        tether_oneline(one, sizeof one, url, 300);
        snprintf(subject, sizeof subject, "browser_act_navigate %s", one);
        if (summary) snprintf(summary, summary_len, "%s", subject);
    } else if (strcmp(action, "click") == 0) {
        const char *sel = json_get_string(args, "selector", NULL);
        if (!sel || !*sel) {
            sb_puts(out, "browser_act: click needs a 'selector'.");
            return 1;
        }
        char one[256];
        tether_oneline(one, sizeof one, sel, 200);
        snprintf(subject, sizeof subject, "browser_act_click %s", one);
        if (summary) snprintf(summary, summary_len, "%s", subject);
    } else if (strcmp(action, "type") == 0) {
        const char *sel = json_get_string(args, "selector", NULL);
        const char *text = json_get_string(args, "text", NULL);
        if (!sel || !*sel || !text) {
            sb_puts(out, "browser_act: type needs a 'selector' and 'text'.");
            return 1;
        }
        char one[256];
        tether_oneline(one, sizeof one, sel, 200);
        /* The text itself is never in the subject or summary. */
        snprintf(subject, sizeof subject, "browser_act_type %s (%zu bytes)",
                 one, strlen(text));
        if (summary) snprintf(summary, summary_len, "%s", subject);
    } else {
        sb_printf(out, "browser_act: unknown action '%s' (navigate, "
                       "click, or type).", action);
        return 1;
    }
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (!takeover_or_explain("browser_act", out)) return 1;
    sb_printf(out,
              "browser_act: page actuation is not available: the DevTools "
              "actuation layer is not landed (see "
              "docs/integration-phase4-browser.md). No action was taken "
              "on any page.");
    return 1;
}

/* ---------------- browser_takeover (U-11) ---------------- */

static int tool_takeover(TetherConfig *cfg, const char *origin,
                         const Json *args, StrBuf *out,
                         char *summary, size_t summary_len) {
    const char *action = json_get_string(args, "action", NULL);
    if (!action || (strcmp(action, "takeover") != 0 &&
                    strcmp(action, "resume") != 0)) {
        sb_puts(out, "browser_takeover: 'action' must be \"takeover\" "
                     "or \"resume\".");
        return 1;
    }
    int resume = strcmp(action, "resume") == 0;
    const char *subject = resume ? "browser_resume" : "browser_takeover";
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    if (resume) {
        int was = g_takeover;
        g_takeover = 0;
        sb_printf(out, was
                  ? "browser_takeover: user control ended; agent browser "
                    "control is resumed (explicit resume).\n"
                  : "browser_takeover: agent browser control was not "
                    "paused; it remains active.\n");
    } else {
        int was = g_takeover;
        g_takeover = 1;
        sb_printf(out, was
                  ? "browser_takeover: browser control is already with "
                    "the user; agent control remains paused.\n"
                  : "browser_takeover: the user has taken over browser "
                    "control; agent browser control is paused until an "
                    "explicit resume.\n");
    }
    return 0;
}

/* ---------------- registration + dispatch ---------------- */

const char TETHER_BROWSER_TOOLS_JSON[] =
    "["
    "{\"name\":\"browser_open\","
    "\"description\":\"Open a page in the workstation's browser (optionally under a named browser_profile from tether.conf, F-12). Only http(s) URLs. Governed by the permission model (gate subject 'browser_open <url>') and paused while a user takeover (U-11) is active. The Tether has no embedded renderer; this launches the workstation's own browser.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"url\":{\"type\":\"string\",\"description\":\"The http(s) URL to open.\"},"
    "\"profile\":{\"type\":\"string\",\"description\":\"Optional named browser profile from tether.conf.\"}"
    "},\"required\":[\"url\"]}},"
    "{\"name\":\"browser_status\","
    "\"description\":\"Report the Tether-side browser state: open page and profile, takeover state (U-11), the downloads root (F-13) and whether it is a configured file root, and the configured profiles (F-12). Gate subject 'browser_status'.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{},\"required\":[]}},"
    "{\"name\":\"browser_inspect\","
    "\"description\":\"Inspect the open page's content. The DevTools actuation layer is not landed: this tool runs its gate ('browser_inspect') and takeover checks, then reports that plainly rather than fabricating page content.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{},\"required\":[]}},"
    "{\"name\":\"browser_act\","
    "\"description\":\"Act on the open page: navigate, click, or type. Each action class is its own gate subject ('browser_act_navigate <url>', 'browser_act_click <selector>', 'browser_act_type <selector> (<n> bytes)'; typed text is never in a subject or summary). The DevTools actuation layer is not landed: after gate and takeover checks this reports unavailable and takes no action.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"action\":{\"type\":\"string\",\"description\":\"navigate, click, or type.\"},"
    "\"url\":{\"type\":\"string\",\"description\":\"For navigate: the http(s) URL.\"},"
    "\"selector\":{\"type\":\"string\",\"description\":\"For click/type: the page element selector.\"},"
    "\"text\":{\"type\":\"string\",\"description\":\"For type: the text to enter (never journaled; only its byte count is).\"}"
    "},\"required\":[\"action\"]}},"
    "{\"name\":\"browser_takeover\","
    "\"description\":\"User takeover of browser control (U-11): action 'takeover' pauses agent browser control (gate subject 'browser_takeover'); action 'resume' is the explicit resumption (gate subject 'browser_resume'). While paused, browser_open/inspect/act refuse.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"action\":{\"type\":\"string\",\"description\":\"takeover or resume.\"}"
    "},\"required\":[\"action\"]}}"
    "]";

int tether_browser_register(void) { return 5; }

int tether_browser_tool_call(TetherConfig *cfg, const char *origin,
                             const char *name, const Json *args,
                             StrBuf *out,
                             char *summary, size_t summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;
    if (strcmp(name, "browser_open") == 0)
        return tool_open(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "browser_status") == 0)
        return tool_status(cfg, origin, out, summary, summary_len);
    if (strcmp(name, "browser_inspect") == 0)
        return tool_inspect(cfg, origin, out, summary, summary_len);
    if (strcmp(name, "browser_act") == 0)
        return tool_act(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "browser_takeover") == 0)
        return tool_takeover(cfg, origin, args, out, summary, summary_len);
    return -1;
}
