/* settings.c - see settings.h. Pure C17.
 *
 * The pure logic (settings model over config.h, the permission-mode
 * reader, the first-run ok/missing/remedy checks, the shortcut
 * table, the view's editing logic) is platform-neutral stdio/string
 * code and is natively unit-tested on the bench. The only Windows
 * code is behind #ifdef _WIN32 at the platform seam: probing for
 * the Tailscale service and opening the browser for sign-in.
 *
 * Colors come only from palette.h. Drawing goes only through
 * draw.h. The settings model in this file never writes
 * tether.conf; the view's Server setup section writes the
 * server-setup keys through app/srvconf.c, the module that
 * owns them.
 */

/* The model probe below walks a directory (dirent on POSIX,
 * FindFirstFileA on Win32); under -std=c17 glibc hides the
 * POSIX declarations without these (app/session.c's pattern). */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif

#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"
#include "browser_panel.h"
#include "palette.h"
#include "palette_file.h"
#include "keys.h"
#include "tray.h" /* mt_tray_flag_on: the minimize_to_tray parse */
#include "pairing.h" /* the short-code pairing card (Step 2) */
#include "../server/core.h" /* tether_data_dir, TETHER_PATH_MAX */

/* ---------- small helpers ---------- */

static void copy_str(char *dst, size_t dst_len, const char *src) {
    if (!dst || dst_len == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void join_path(char *out, size_t out_len, const char *dir,
                      const char *name) {
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    if (!dir || !*dir) {
        copy_str(out, out_len, name);
        return;
    }
    size_t dlen = strlen(dir);
    if (dlen && dir[dlen - 1] == sep)
        snprintf(out, out_len, "%s%s", dir, name);
    else
        snprintf(out, out_len, "%s%c%s", dir, sep, name);
}

int mt_settings_path_exists(const char *path) {
    if (!path || !*path) return 0;
    struct stat st;
    return stat(path, &st) == 0;
}

/* ---------- settings model ---------- */

int mt_settings_agent_mode_valid(const char *value) {
    if (!value) return 0;
    return strcmp(value, "oneshot") == 0 || strcmp(value, "session") == 0;
}

int mt_settings_get_repo_dir(char *out, size_t n) { return mt_config_get("repo_dir", out, n); }
int mt_settings_set_repo_dir(const char *v) { return mt_config_set("repo_dir", v); }
int mt_settings_get_agent_command(char *out, size_t n) { return mt_config_get("agent_command", out, n); }
int mt_settings_set_agent_command(const char *v) { return mt_config_set("agent_command", v); }
int mt_settings_get_agent_args(char *out, size_t n) { return mt_config_get("agent_args", out, n); }
int mt_settings_set_agent_args(const char *v) { return mt_config_set("agent_args", v); }
int mt_settings_get_agent_mode(char *out, size_t n) { return mt_config_get("agent_mode", out, n); }
int mt_settings_get_voice_wake(char *out, size_t n) { return mt_config_get("voice_wake", out, n); }
int mt_settings_set_voice_wake(const char *v) { return mt_config_set("voice_wake", v); }

int mt_settings_set_agent_mode(const char *value) {
    if (!mt_settings_agent_mode_valid(value)) return 0;
    return mt_config_set("agent_mode", value);
}

/* ---------- Phase 3 Remote model (CHAT-SPAN 4.2) ---------- */

int mt_settings_transport_valid(const char *value) {
    if (!value) return 0;
    return strcmp(value, "local") == 0 || strcmp(value, "remote") == 0;
}

int mt_settings_remote_port_valid(const char *value) {
    if (!value || !*value) return 0;
    long n = 0;
    for (const char *p = value; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        n = n * 10 + (*p - '0');
        if (n > 65535) return 0;
    }
    return n >= 1 && n <= 65535;
}

int mt_settings_get_agent_transport(char *out, size_t n) { return mt_config_get("agent_transport", out, n); }
int mt_settings_get_remote_target(char *out, size_t n) { return mt_config_get("remote_target", out, n); }
int mt_settings_set_remote_target(const char *v) { return mt_config_set("remote_target", v); }
int mt_settings_get_remote_host(char *out, size_t n) { return mt_config_get("remote_host", out, n); }
int mt_settings_set_remote_host(const char *v) { return mt_config_set("remote_host", v); }
int mt_settings_get_remote_port(char *out, size_t n) { return mt_config_get("remote_port", out, n); }
int mt_settings_get_remote_chatd_command(char *out, size_t n) { return mt_config_get("remote_chatd_command", out, n); }
int mt_settings_set_remote_chatd_command(const char *v) { return mt_config_set("remote_chatd_command", v); }

int mt_settings_set_agent_transport(const char *value) {
    if (!mt_settings_transport_valid(value)) return 0;
    return mt_config_set("agent_transport", value);
}

int mt_settings_set_remote_port(const char *value) {
    if (!mt_settings_remote_port_valid(value)) return 0;
    return mt_config_set("remote_port", value);
}

/* ---------- chat pairing token: presence and write paths -------
 * Presence is the only read (remote.c computes it the same way).
 * The value crosses this module only in the two write paths and
 * in the view's show-once buffer; it is never written to
 * tether-app.conf, app.journal, or any log. */

int mt_settings_chat_token_set_in(const char *data_dir) {
    if (!data_dir || !*data_dir) return 0;
    char path[TETHER_PATH_MAX];
    join_path(path, sizeof path, data_dir, "chat-token.txt");
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int set = 0;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' &&
            c != '\v' && c != '\f') {
            set = 1;
            break;
        }
    }
    fclose(f);
    return set;
}

int mt_settings_chat_token_set(void) {
    char dir[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    return mt_settings_chat_token_set_in(dir);
}

/* The platform seam's CSPRNG (defined at the seam below). */
static int platform_random_bytes(unsigned char *buf, size_t len);

static int chat_token_write(const char *value) {
    char dir[TETHER_PATH_MAX];
    char path[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    join_path(path, sizeof path, dir, "chat-token.txt");
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fputs(value, f) >= 0 && fputc('\n', f) != EOF;
    if (fclose(f) != 0) ok = 0;
    if (!ok) return 0;
#ifndef _WIN32
    /* Owner-only where the OS offers it. On Windows the data
     * directory's own ACLs are the offer; nothing extra is set. */
    chmod(path, 0600);
#endif
    return 1;
}

int mt_settings_mint_chat_token(char *out_hex, size_t out_len) {
    if (!out_hex || out_len < 33) return 0;
    unsigned char raw[16];
    if (!platform_random_bytes(raw, sizeof raw)) return 0;
    static const char hexd[] = "0123456789abcdef";
    char hex[33];
    for (int i = 0; i < 16; i++) {
        hex[i * 2] = hexd[raw[i] >> 4];
        hex[i * 2 + 1] = hexd[raw[i] & 0x0F];
    }
    hex[32] = '\0';
    if (!chat_token_write(hex)) return 0;
    copy_str(out_hex, out_len, hex);
    return 1;
}

int mt_settings_replace_chat_token(const char *value) {
    if (!value) return 0;
    /* Trim surrounding whitespace; refuse anything empty,
     * over-long, or carrying whitespace/control inside (a token
     * is one line of one file). */
    while (*value == ' ' || *value == '\t' || *value == '\r' ||
           *value == '\n')
        value++;
    size_t n = strlen(value);
    while (n > 0 && (value[n - 1] == ' ' || value[n - 1] == '\t' ||
                     value[n - 1] == '\r' || value[n - 1] == '\n'))
        n--;
    if (n == 0 || n > 128) return 0;
    char clean[129];
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c <= ' ' || c == 0x7F) return 0;
        clean[i] = (char)c;
    }
    clean[n] = '\0';
    return chat_token_write(clean);
}

const char MT_TOKEN_ONCE_TEXT[] =
    "This is the chat pairing token. It will not be shown again. "
    "Carry it to the bench by a channel you choose and put it in "
    "the bridge config as chat_token.";

int mt_settings_read_permission_mode_from(const char *conf_path,
                                          char *out, size_t out_len) {
    if (out && out_len) out[0] = '\0';
    if (!conf_path || !out || out_len == 0) return 0;
    FILE *f = fopen(conf_path, "rb");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "permission_mode=", 16) != 0) continue;
        char *val = line + 16;
        while (*val == ' ' || *val == '\t') val++;
        val[strcspn(val, "\r\n \t")] = '\0';
        if (strcmp(val, "ask-first") == 0 ||
            strcmp(val, "always-allow") == 0) {
            copy_str(out, out_len, val);
            found = 1;
        }
        break; /* first occurrence decides, matching the server */
    }
    fclose(f);
    return found;
}

int mt_settings_read_permission_mode(char *out, size_t out_len) {
    char dir[TETHER_PATH_MAX];
    char path[TETHER_PATH_MAX];
    tether_data_dir(dir, sizeof dir);
    join_path(path, sizeof path, dir, "tether.conf");
    return mt_settings_read_permission_mode_from(path, out, out_len);
}

int mt_settings_load(MtSettings *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    mt_config_get("repo_dir", out->repo_dir, sizeof out->repo_dir);
    mt_config_get("agent_command", out->agent_command, sizeof out->agent_command);
    mt_config_get("agent_args", out->agent_args, sizeof out->agent_args);
    if (!mt_config_get("agent_mode", out->agent_mode, sizeof out->agent_mode))
        copy_str(out->agent_mode, sizeof out->agent_mode, "oneshot");
    if (!mt_config_get("voice_wake", out->voice_wake, sizeof out->voice_wake))
        copy_str(out->voice_wake, sizeof out->voice_wake, "tether");
    if (!mt_config_get("appearance", out->appearance, sizeof out->appearance))
        copy_str(out->appearance, sizeof out->appearance, "dark");
    mt_config_get("palette_file", out->palette_file, sizeof out->palette_file);
    if (!mt_config_get("agent_transport", out->agent_transport,
                       sizeof out->agent_transport))
        copy_str(out->agent_transport, sizeof out->agent_transport, "local");
    if (!mt_config_get("remote_target", out->remote_target,
                       sizeof out->remote_target))
        copy_str(out->remote_target, sizeof out->remote_target, "bench");
    mt_config_get("remote_host", out->remote_host, sizeof out->remote_host);
    if (!mt_config_get("remote_port", out->remote_port,
                       sizeof out->remote_port))
        copy_str(out->remote_port, sizeof out->remote_port, "8738");
    mt_config_get("remote_chatd_command", out->remote_chatd_command,
                  sizeof out->remote_chatd_command);
    /* F-12: the profile selection lives in the browser panel
     * module's config key; mirror it into the field buffer. */
    if (!mt_browser_profile_get_selected(out->browser_profile,
                                         sizeof out->browser_profile))
        out->browser_profile[0] = '\0';
    /* App shell: the minimize_to_tray key, normalized through
     * the tray module's parser (any on-spelling is "on";
     * anything else, an absent key included, is "off"). */
    {
        char raw[16];
        int on = mt_config_get("minimize_to_tray", raw,
                               sizeof raw) &&
                 mt_tray_flag_on(raw);
        copy_str(out->minimize_to_tray,
                 sizeof out->minimize_to_tray, on ? "on" : "off");
    }
    out->permission_mode_known =
        mt_settings_read_permission_mode(out->permission_mode,
                                         sizeof out->permission_mode);
    return 1;
}

int mt_settings_save(const MtSettings *s) {
    if (!s) return 0;
    if (!mt_settings_agent_mode_valid(s->agent_mode)) return 0;
    /* Refusals before any write, mirroring the agent_mode rule:
     * an invalid transport or port writes nothing at all. */
    if (!mt_settings_transport_valid(s->agent_transport)) return 0;
    if (!mt_settings_remote_port_valid(s->remote_port)) return 0;
    int ok = 1;
    if (!mt_config_set("repo_dir", s->repo_dir)) ok = 0;
    if (!mt_config_set("agent_command", s->agent_command)) ok = 0;
    if (!mt_config_set("agent_args", s->agent_args)) ok = 0;
    if (!mt_config_set("agent_mode", s->agent_mode)) ok = 0;
    if (!mt_config_set("voice_wake", s->voice_wake)) ok = 0;
    if (!mt_config_set("appearance",
                       s->appearance[0] ? s->appearance : "dark")) ok = 0;
    if (!mt_config_set("palette_file", s->palette_file)) ok = 0;
    if (!mt_config_set("agent_transport", s->agent_transport)) ok = 0;
    if (!mt_config_set("remote_target", s->remote_target)) ok = 0;
    if (!mt_config_set("remote_host", s->remote_host)) ok = 0;
    if (!mt_config_set("remote_port", s->remote_port)) ok = 0;
    if (!mt_config_set("remote_chatd_command", s->remote_chatd_command)) ok = 0;
    /* F-12: stored through the panel module, which validates
     * the name and refuses an invalid one (nothing written). */
    if (!mt_browser_profile_set_selected(s->browser_profile)) ok = 0;
    /* App shell: stored normalized, so the file always carries
     * the plain on/off the window's reader expects, whatever
     * spelling the field was left holding. */
    if (!mt_config_set("minimize_to_tray",
                       mt_tray_flag_on(s->minimize_to_tray)
                           ? "on" : "off"))
        ok = 0;
    return ok;
}

/* ---------- first-run checks (pure) ---------- */

static void check_fill(MtCheckResult *out, MtCheckId id, int ok, int blocking,
                       const char *name, const char *detail,
                       const char *remedy) {
    memset(out, 0, sizeof *out);
    out->id = id;
    out->ok = ok ? 1 : 0;
    out->blocking = blocking ? 1 : 0;
    copy_str(out->name, sizeof out->name, name);
    copy_str(out->detail, sizeof out->detail, detail);
    copy_str(out->remedy, sizeof out->remedy, ok ? "" : remedy);
}

void mt_check_server_exe(const MtFirstRunProbes *p, MtCheckResult *out) {
    int ok = p && p->server_exe_present;
    check_fill(out, MT_CHECK_SERVER_EXE, ok, 1, "Tether server",
               ok ? "tether-server is beside the app."
                  : "tether-server was not found beside the app.",
               "Put tether-server.exe in the same folder as the app "
               "(the release download includes both), then check again.");
}

void mt_check_agent_configured(const MtFirstRunProbes *p, MtCheckResult *out) {
    int ok = p && p->agent_command && p->agent_command[0];
    check_fill(out, MT_CHECK_AGENT_CONFIGURED, ok, 1, "Agent configured",
               ok ? "An agent command is set."
                  : "No agent command is set yet.",
               "Set Agent command in Settings below (the local agent "
               "program the conversation layer runs), then Save.");
}

void mt_check_repo_dir(const MtFirstRunProbes *p, MtCheckResult *out) {
    int set = p && p->repo_dir && p->repo_dir[0];
    int ok = set && p->repo_dir_exists && p->repo_is_git;
    const char *detail = "The repository folder is a git checkout.";
    const char *remedy =
        "Set Repository folder in Settings to your muse-tether git "
        "checkout (the folder containing .git), then Save.";
    if (!set) {
        detail = "No repository folder is set yet.";
    } else if (!p->repo_dir_exists) {
        detail = "The repository folder does not exist.";
        remedy = "Set Repository folder in Settings to a folder that "
                 "exists on this machine, then Save.";
    } else if (!p->repo_is_git) {
        detail = "The repository folder exists but is not a git checkout.";
        remedy = "Point Repository folder at the muse-tether checkout "
                 "(the folder containing .git), then Save.";
    }
    check_fill(out, MT_CHECK_REPO_DIR, ok, 1, "Repository folder",
               detail, remedy);
}

void mt_check_tailscale(const MtFirstRunProbes *p, MtCheckResult *out) {
    int ok = p && p->tailscale_present;
    check_fill(out, MT_CHECK_TAILSCALE, ok, 1, "Tailscale",
               ok ? "Tailscale answers on this machine."
                  : "Tailscale was not found on this machine.",
               "Install Tailscale on this computer and sign in to your "
               "tailnet; the tether reaches the other machine through it.");
}

void mt_check_eagle_ear(const MtFirstRunProbes *p, MtCheckResult *out) {
    int dll = p && p->eagle_dll_present;
    int model = p && p->eagle_model_present;
    int ok = dll && model;
    const char *detail = "Eagle Ear voice engine and model are present.";
    const char *remedy =
        "Voice input stays off until the Eagle Ear DLL and its model "
        "are in place; everything else works without them.";
    if (!dll && !model) {
        detail = "Eagle Ear DLL and model are not present (optional).";
    } else if (!dll) {
        detail = "The Eagle Ear model is present but the DLL is not (optional).";
    } else if (!model) {
        detail = "The Eagle Ear DLL is present but its model is not (optional).";
        remedy = "Download the Eagle Ear model (its weights keep their "
                 "own CC-BY-4.0 license) into the model folder; voice "
                 "input stays off until then, and everything else works.";
    }
    /* Reported, never blocking: section 11. */
    check_fill(out, MT_CHECK_EAGLE_EAR, ok, 0, "Eagle Ear voice (optional)",
               detail, remedy);
}

/* ---------- Phase 3 Remote checks (CHAT-SPAN 4.5) ----------
 * All three are reported, never blocking (blocking = 0), and
 * mt_first_run_run adds them only when the transport is remote,
 * so local mode never sees them. */

void mt_check_remote_token(const MtFirstRunProbes *p, MtCheckResult *out) {
    int ok = p && p->chat_token_set;
    check_fill(out, MT_CHECK_REMOTE_TOKEN, ok, 0, "Chat pairing token",
               ok ? "A chat pairing token is set."
                  : "No chat pairing token is set yet.",
               "Open the Remote section of Settings and use Generate "
               "to mint a chat pairing token (or Replace to paste "
               "one), then carry it to the bench by a channel you "
               "choose.");
}

void mt_check_remote_chatd(const MtFirstRunProbes *p, MtCheckResult *out) {
    int ok = p && p->chatd_exe_present;
    check_fill(out, MT_CHECK_REMOTE_CHATD, ok, 0, "Chat rendezvous (chatd)",
               ok ? "tether-chatd is in place."
                  : "tether-chatd was not found.",
               "Put tether-chatd.exe beside the app (it is part of "
               "the build, next to muse-tether-app.exe), or set the "
               "chatd path in the Remote section of Settings.");
}

/* Parse one dotted-quad component: 1-3 digits, value <= 255, and
 * the whole component must be consumed. */
static int parse_octet(const char **pp, int *out) {
    const char *p = *pp;
    if (*p < '0' || *p > '9') return 0;
    int v = 0, digits = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        if (++digits > 3 || v > 255) return 0;
        p++;
    }
    *pp = p;
    *out = v;
    return 1;
}

/* 1 when host parses as an IPv4 address inside 100.64.0.0/10
 * (first octet 100, second octet 64..127). Format only. */
static int ipv4_in_cgnat(const char *host) {
    if (!host || !*host) return 0;
    int oct[4];
    const char *p = host;
    for (int i = 0; i < 4; i++) {
        if (!parse_octet(&p, &oct[i])) return 0;
        if (i < 3) {
            if (*p != '.') return 0;
            p++;
        }
    }
    if (*p != '\0') return 0;
    return oct[0] == 100 && oct[1] >= 64 && oct[1] <= 127;
}

void mt_check_remote_host(const MtFirstRunProbes *p, MtCheckResult *out) {
    const char *host = p ? p->remote_host : NULL;
    int ok = ipv4_in_cgnat(host);
    check_fill(out, MT_CHECK_REMOTE_HOST, ok, 0,
               "Remote host format (format check only)",
               ok ? "remote_host parses as an IPv4 address inside "
                    "100.64.0.0/10. This is a format check only; "
                    "it does not test whether the address answers."
                  : "remote_host is not an IPv4 address inside "
                    "100.64.0.0/10. This is a format check only; "
                    "it does not test whether the address answers.",
               "Set This machine's tailnet address in the Remote "
               "section of Settings to the address Tailscale "
               "reports for this machine (it starts with 100.), "
               "then Save.");
}

int mt_first_run_run(const MtFirstRunProbes *p, MtCheckResult *out, int max) {
    if (!out || max <= 0) return 0;
    MtCheckResult all[MT_CHECK_COUNT];
    mt_check_server_exe(p, &all[0]);
    mt_check_agent_configured(p, &all[1]);
    mt_check_repo_dir(p, &all[2]);
    mt_check_tailscale(p, &all[3]);
    mt_check_eagle_ear(p, &all[4]);
    int total = 5;
    if (p && p->agent_transport &&
        strcmp(p->agent_transport, "remote") == 0) {
        mt_check_remote_token(p, &all[5]);
        mt_check_remote_chatd(p, &all[6]);
        mt_check_remote_host(p, &all[7]);
        total = MT_CHECK_COUNT;
    }
    int n = max < total ? max : total;
    memcpy(out, all, (size_t)n * sizeof *out);
    return n;
}

int mt_first_run_blocking_pass(const MtCheckResult *r, int count) {
    if (!r || count <= 0) return 0;
    for (int i = 0; i < count; i++)
        if (r[i].blocking && !r[i].ok) return 0;
    return 1;
}

int mt_first_run_all_pass(const MtCheckResult *r, int count) {
    if (!r || count <= 0) return 0;
    for (int i = 0; i < count; i++)
        if (!r[i].ok) return 0;
    return 1;
}

/* ---------- platform seam: probing ---------- */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h> /* ShellExecuteW */
#include <bcrypt.h>   /* BCryptGenRandom: the token CSPRNG */

/* 128-bit token minting draws from the OS CSPRNG. */
static int platform_random_bytes(unsigned char *buf, size_t len) {
    if (!buf || len == 0) return 0;
    return BCryptGenRandom(NULL, buf, (ULONG)len,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

/* Tailscale is present when the CLI is on PATH or the Tailscale
 * service exists and is not stopped. */
static int platform_tailscale_present(void) {
    wchar_t found[MAX_PATH];
    if (SearchPathW(NULL, L"tailscale.exe", NULL, MAX_PATH, found, NULL) > 0)
        return 1;
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return 0;
    SC_HANDLE svc = OpenServiceW(scm, L"Tailscale", SERVICE_QUERY_STATUS);
    int present = 0;
    if (svc) {
        SERVICE_STATUS_PROCESS st;
        DWORD need = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO,
                                 (LPBYTE)&st, sizeof st, &need) &&
            st.dwCurrentState != SERVICE_STOPPED)
            present = 1;
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return present;
}

int mt_signin_open(void) {
    HINSTANCE rc = ShellExecuteW(NULL, L"open", L"https://claude.ai/login",
                                 NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)rc > 32;
}
#else
static int platform_tailscale_present(void) {
    /* No service manager to ask on the bench; the CLI on PATH is
     * the portable signal. system() is avoided on purpose. */
    return mt_settings_path_exists("/usr/bin/tailscale") ||
           mt_settings_path_exists("/usr/local/bin/tailscale");
}

int mt_signin_open(void) {
    /* Opening a browser is a Windows-app act; the bench build has
     * no browser to open. Reported honestly as not done. */
    return 0;
}

static int platform_random_bytes(unsigned char *buf, size_t len) {
    if (!buf || len == 0) return 0;
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return 0;
    size_t got = fread(buf, 1, len, f);
    fclose(f);
    return got == len;
}
#endif /* _WIN32 */

/* ---------- the Eagle Ear model probe ----------
 * The engine's loader (eagleear-c core/model.c) takes its
 * weights from model_weights.safetensors, or any *.safetensors
 * in the folder, and also requires a tokenizer file whose name
 * ends in tokenizer.model (app/voice.c's probe checks the same
 * rules from the other side). The first-run probe follows the
 * loader, not folder existence, so a present-but-incomplete
 * model folder is reported missing here exactly as the engine
 * would fail to open it. */

#ifndef _WIN32
#include <dirent.h>
#endif

/* 1 when dir holds a regular file whose name ends in suffix. */
static int dir_has_file_ending(const char *dir, const char *suffix) {
    if (!dir || !*dir || !suffix) return 0;
#ifdef _WIN32
    char pat[TETHER_PATH_MAX];
    size_t n = strlen(dir);
    const char *sep =
        (n > 0 && (dir[n - 1] == '\\' || dir[n - 1] == '/'))
            ? "" : "\\";
    if (snprintf(pat, sizeof pat, "%s%s*%s", dir, sep, suffix) >=
        (int)sizeof pat)
        return 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            found = 1;
            break;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    size_t sl = strlen(suffix);
    int found = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t nl = strlen(de->d_name);
        if (nl < sl || strcmp(de->d_name + nl - sl, suffix) != 0)
            continue;
        char full[TETHER_PATH_MAX];
        join_path(full, sizeof full, dir, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
#endif
}

/* 1 when dir is a model folder the loader can open: a weights
 * file (any name ending in .safetensors) and a tokenizer file
 * (any name ending in tokenizer.model). */
static int eagle_model_dir_complete(const char *dir) {
    return dir_has_file_ending(dir, ".safetensors") &&
           dir_has_file_ending(dir, "tokenizer.model");
}

void mt_first_run_probe(MtFirstRunProbes *p, const char *app_dir,
                        const MtSettings *settings,
                        const char *eagle_model_dir,
                        char *repo_buf, size_t repo_buf_len,
                        char *agent_buf, size_t agent_buf_len) {
    if (!p) return;
    memset(p, 0, sizeof *p);
    if (!app_dir) app_dir = "";
    if (settings) {
        copy_str(repo_buf, repo_buf_len, settings->repo_dir);
        copy_str(agent_buf, agent_buf_len, settings->agent_command);
    } else {
        if (repo_buf && repo_buf_len) repo_buf[0] = '\0';
        if (agent_buf && agent_buf_len) agent_buf[0] = '\0';
    }
    p->repo_dir = repo_buf;
    p->agent_command = agent_buf;

    char path[TETHER_PATH_MAX];
#ifdef _WIN32
    join_path(path, sizeof path, app_dir, "tether-server.exe");
#else
    join_path(path, sizeof path, app_dir, "tether-server");
    if (!mt_settings_path_exists(path))
        join_path(path, sizeof path, app_dir, "tether-server.exe");
#endif
    p->server_exe_present = mt_settings_path_exists(path);

    if (repo_buf && *repo_buf) {
        p->repo_dir_exists = mt_settings_path_exists(repo_buf);
        char gitpath[TETHER_PATH_MAX];
        join_path(gitpath, sizeof gitpath, repo_buf, ".git");
        p->repo_is_git = mt_settings_path_exists(gitpath);
    }
    p->tailscale_present = platform_tailscale_present();

#ifdef _WIN32
    join_path(path, sizeof path, app_dir, "eagle_ear.dll");
#else
    join_path(path, sizeof path, app_dir, "libeagle_ear.so");
    if (!mt_settings_path_exists(path))
        join_path(path, sizeof path, app_dir, "eagle_ear.dll");
#endif
    p->eagle_dll_present = mt_settings_path_exists(path);
    if (eagle_model_dir && *eagle_model_dir) {
        /* The folder the engine will actually open (the voice
         * worker's resolved dir, handed in by the window):
         * probed by the loader's rules, like the fallback. */
        p->eagle_model_present =
            eagle_model_dir_complete(eagle_model_dir);
    } else {
        /* No resolved dir (the worker has not probed yet, or
         * the DLL is absent): the engine's default location
         * beside the app, <app dir>\models\parakeet-tdt-0.6b-v2,
         * under the same rules. */
        char models_dir[TETHER_PATH_MAX];
        join_path(path, sizeof path, app_dir, "models");
        join_path(models_dir, sizeof models_dir, path,
                  "parakeet-tdt-0.6b-v2");
        p->eagle_model_present =
            eagle_model_dir_complete(models_dir);
    }

    /* Phase 3 Remote probes: the transport and host strings point
     * at the caller's settings (the snapshot is consumed while
     * they live, like repo_buf/agent_buf above); token presence
     * and the chatd location are computed here. */
    if (settings) {
        p->agent_transport = settings->agent_transport;
        p->remote_host = settings->remote_host;
        if (settings->remote_chatd_command[0]) {
            p->chatd_exe_present =
                mt_settings_path_exists(settings->remote_chatd_command);
        } else {
#ifdef _WIN32
            join_path(path, sizeof path, app_dir, "tether-chatd.exe");
#else
            join_path(path, sizeof path, app_dir, "tether-chatd");
            if (!mt_settings_path_exists(path))
                join_path(path, sizeof path, app_dir, "tether-chatd.exe");
#endif
            p->chatd_exe_present = mt_settings_path_exists(path);
        }
    }
    p->chat_token_set = mt_settings_chat_token_set();
}

/* ---------- sign-in text ---------- */

const char MT_SIGNIN_TEXT[] =
    "Sign-in happens in your browser, at the official Muse login "
    "page, with your saved password or passkey. This app never sees "
    "or stores your password, and it never extracts tokens, cookies, "
    "or saved passwords from the browser. Nothing returns to the app "
    "yet: the sign-in return flow is a later step.";

/* ---------- shortcuts (normative data, section 11) ---------- */

static const MtShortcut k_shortcuts[] = {
    { "Ctrl+Enter",     "Send the message",                    MT_ACTION_SEND,        -1 },
    { "Ctrl+Alt+Space", "Dictation toggle (voice dictation)",  MT_ACTION_PUSH_TO_TALK, -1 },
    { "Ctrl+1",         "Switch to the Chat view",             MT_ACTION_SWITCH_VIEW, MT_VIEW_CHAT },
    { "Ctrl+2",         "Switch to the Sessions view",         MT_ACTION_SWITCH_VIEW, MT_VIEW_SESSIONS },
    { "Ctrl+3",         "Switch to the Files view",            MT_ACTION_SWITCH_VIEW, MT_VIEW_FILES },
    { "Ctrl+4",         "Switch to the Journal view",          MT_ACTION_SWITCH_VIEW, MT_VIEW_JOURNAL },
    { "Ctrl+5",         "Switch to the Activity view",         MT_ACTION_SWITCH_VIEW, MT_VIEW_ACTIVITY },
    { "Ctrl+6",         "Switch to the Settings view",         MT_ACTION_SWITCH_VIEW, MT_VIEW_SETTINGS },
    { "Ctrl+7",         "Switch to the Browser view",          MT_ACTION_SWITCH_VIEW, MT_VIEW_BROWSER },
    { "Ctrl+8",         "Switch to the Tasks view",            MT_ACTION_SWITCH_VIEW, MT_VIEW_TASKS },
    { "Esc",            "Stop the running agent, or cancel the armed shell command",
      MT_ACTION_STOP_CANCEL, -1 },
};

int mt_shortcuts_count(void) {
    return (int)(sizeof k_shortcuts / sizeof k_shortcuts[0]);
}

const MtShortcut *mt_shortcuts(void) { return k_shortcuts; }

const MtShortcut *mt_shortcut_for_view_key(int digit) {
    if (digit < 1 || digit > MT_VIEW_COUNT) return NULL;
    for (int i = 0; i < mt_shortcuts_count(); i++)
        if (k_shortcuts[i].action == MT_ACTION_SWITCH_VIEW &&
            k_shortcuts[i].view == digit - 1)
            return &k_shortcuts[i];
    return NULL;
}

/* ---------- Settings view ---------- */

static const char *k_field_labels[MT_FIELD_COUNT] = {
    "Repository folder (repo_dir)",
    "Agent command (agent_command)",
    "Agent arguments (agent_args)",
    "Agent mode (agent_mode: oneshot or session)",
    "Voice wake phrase (voice_wake)",
    "Transport (agent_transport: click to switch local / remote)",
    "Remote target (remote_target)",
    "This machine's tailnet address (remote_host)",
    "Remote port (remote_port: 1 to 65535)",
    "Chat rendezvous path (remote_chatd_command; empty = tether-chatd.exe beside the app)",
    "Replace chat pairing token (paste a value, then press Replace token)",
    "Palette file (palette_file; empty = built-in palette)",
    "Browser profile (empty = the browser's default profile)",
    /* The Server setup section paints these two itself; the
     * labels exist so the array covers MT_FIELD_COUNT. */
    "Listen port (Server setup section below)",
    "Replace server pairing token (Server setup section below)",
    "Minimize to tray (minimize_to_tray: click to switch on / off, then Save)",
};

char *mt_settings_field_buffer(MtSettingsView *v, MtSettingsField f,
                               size_t *out_len) {
    if (!v) return NULL;
    char *buf = NULL;
    size_t cap = 0;
    switch (f) {
        case MT_FIELD_REPO_DIR:      buf = v->settings.repo_dir;      cap = sizeof v->settings.repo_dir; break;
        case MT_FIELD_AGENT_COMMAND: buf = v->settings.agent_command; cap = sizeof v->settings.agent_command; break;
        case MT_FIELD_AGENT_ARGS:    buf = v->settings.agent_args;    cap = sizeof v->settings.agent_args; break;
        case MT_FIELD_AGENT_MODE:    buf = v->settings.agent_mode;    cap = sizeof v->settings.agent_mode; break;
        case MT_FIELD_VOICE_WAKE:    buf = v->settings.voice_wake;    cap = sizeof v->settings.voice_wake; break;
        case MT_FIELD_TRANSPORT:     buf = v->settings.agent_transport; cap = sizeof v->settings.agent_transport; break;
        case MT_FIELD_REMOTE_TARGET: buf = v->settings.remote_target; cap = sizeof v->settings.remote_target; break;
        case MT_FIELD_REMOTE_HOST:   buf = v->settings.remote_host;   cap = sizeof v->settings.remote_host; break;
        case MT_FIELD_REMOTE_PORT:   buf = v->settings.remote_port;   cap = sizeof v->settings.remote_port; break;
        case MT_FIELD_REMOTE_CHATD_COMMAND: buf = v->settings.remote_chatd_command; cap = sizeof v->settings.remote_chatd_command; break;
        case MT_FIELD_REMOTE_TOKEN_REPLACE: buf = v->token_replace;  cap = sizeof v->token_replace; break;
        case MT_FIELD_PALETTE_FILE:  buf = v->settings.palette_file;  cap = sizeof v->settings.palette_file; break;
        case MT_FIELD_BROWSER_PROFILE: buf = v->settings.browser_profile; cap = sizeof v->settings.browser_profile; break;
        case MT_FIELD_SRV_PORT:      buf = v->srv_port;           cap = sizeof v->srv_port; break;
        case MT_FIELD_SRV_TOKEN_REPLACE: buf = v->srv_token_replace; cap = sizeof v->srv_token_replace; break;
        case MT_FIELD_MINIMIZE_TO_TRAY: buf = v->settings.minimize_to_tray; cap = sizeof v->settings.minimize_to_tray; break;
        default: return NULL;
    }
    if (out_len) *out_len = cap;
    return buf;
}

void mt_settings_view_init(MtSettingsView *view) {
    if (!view) return;
    memset(view, 0, sizeof *view);
    view->focus = -1;
    view->key_capture = -1;
    mt_keys_load(&view->bindings);
    copy_str(view->key_status, sizeof view->key_status,
             "Click a shortcut row, then press the new combination.");
    copy_str(view->palette_status, sizeof view->palette_status,
             "Palette files are re-checked about every two seconds "
             "while the app runs, and by the Reload button below.");
    mt_settings_load(&view->settings);
    mt_settings_view_srv_refresh(view);
    copy_str(view->srv_status, sizeof view->srv_status,
             "Server setup writes tether.conf at once (it is "
             "not part of Save). Changes apply when the server "
             "next starts: the next Connect, or at once when "
             "the window reconnects a live tether.");
    copy_str(view->status, sizeof view->status,
             "Changes are not saved until you press Save.");
}

void mt_settings_view_set_checks(MtSettingsView *view,
                                 const MtCheckResult *results, int count) {
    if (!view) return;
    if (!results || count < 0) count = 0;
    if (count > MT_CHECK_COUNT) count = MT_CHECK_COUNT;
    view->check_count = count;
    for (int i = 0; i < count; i++) view->checks[i] = results[i];
}

int mt_settings_char(MtSettingsView *view, int codepoint) {
    if (!view || view->focus < 0 || view->focus >= MT_FIELD_COUNT) return 0;
    size_t cap = 0;
    char *buf = mt_settings_field_buffer(view, (MtSettingsField)view->focus, &cap);
    if (!buf) return 0;
    size_t len = strlen(buf);
    if (codepoint == 8 || codepoint == 127) {
        if (len) buf[len - 1] = '\0';
        return 1;
    }
    if (codepoint < 32 || codepoint > 126) return 0;
    if (len + 1 >= cap) return 0;
    buf[len] = (char)codepoint;
    buf[len + 1] = '\0';
    return 1;
}

void mt_settings_clear_token_once(MtSettingsView *view) {
    if (!view) return;
    memset(view->token_once, 0, sizeof view->token_once);
    view->show_token_once = 0;
}

/* ---------- setup wizard model (face pass) ----------
 * Pure: the five step lines and the verdict, computed from
 * the applied snapshot, the permission mode, and the app's
 * live connection state. The view paints exactly what is
 * computed here, so the bench tests below the line cover
 * every word the owner reads at the top of Settings. */

static void setup_step_fill(MtSetupStep *s, MtSetupStepId id,
                            int ok, const char *title,
                            const char *line) {
    s->id = id;
    s->ok = ok;
    copy_str(s->title, sizeof s->title, title);
    copy_str(s->line, sizeof s->line, line);
}

void mt_setup_steps(const MtSrvConf *srv, const char *perm_mode,
                    int perm_mode_known, int server_connected,
                    const char *server_version,
                    const char *listen_host,
                    MtSetupStep out[MT_STEP_COUNT],
                    MtSetupVerdict *verdict) {
    MtSrvConf blank;
    if (!srv) {
        memset(&blank, 0, sizeof blank);
        blank.listen_port = 8737;
        srv = &blank;
    }
    char line[512];
    const char *mode = (perm_mode_known && perm_mode && perm_mode[0])
                           ? perm_mode : "ask-first";
    int always_allow = strcmp(mode, "always-allow") == 0;

    /* Step 1: the server itself. */
    if (server_connected) {
        if (server_version && server_version[0])
            snprintf(line, sizeof line,
                     "Running: the Tether server (version %s) is "
                     "connected to this app.", server_version);
        else
            snprintf(line, sizeof line,
                     "Running: the Tether server is connected to "
                     "this app.");
        setup_step_fill(&out[MT_STEP_SERVER], MT_STEP_SERVER, 1,
                        "Step 1: Server", line);
    } else {
        setup_step_fill(&out[MT_STEP_SERVER], MT_STEP_SERVER, 0,
                        "Step 1: Server",
                        "Not connected yet. Press Connect in the "
                        "left rail; the server starts with the "
                        "settings on this page.");
    }

    /* Step 2: pairing. The short-code flow is the primary
     * path (a client connects, the wizard shows its code and
     * address, the owner approves); the token below it is the
     * advanced path and the listener's own key. Its value is
     * presence only here, always. */
    if (srv->token_set)
        setup_step_fill(&out[MT_STEP_TOKEN], MT_STEP_TOKEN, 1,
                        "Step 2: Pairing",
                        "Set, and never shown here. A new client "
                        "pairs with a short code: it connects, the "
                        "card below shows its code and address, "
                        "and you approve it. Nothing is read "
                        "aloud or typed. The token under this "
                        "step is the advanced path, for a client "
                        "that carries it directly.");
    else
        setup_step_fill(&out[MT_STEP_TOKEN], MT_STEP_TOKEN, 0,
                        "Step 2: Pairing",
                        "Not set yet. Generate a token below: "
                        "without one the listener will not "
                        "start. Once it is set, a new client "
                        "pairs with a short code you approve "
                        "here, and the token itself is only the "
                        "advanced path.");

    /* Step 3: the file folder(s). */
    if (srv->file_root_count > 0) {
        snprintf(line, sizeof line,
                 "%d folder(s) chosen. The server's file tools "
                 "may touch only what is inside them.",
                 srv->file_root_count);
        setup_step_fill(&out[MT_STEP_FILE_ROOT], MT_STEP_FILE_ROOT,
                        1, "Step 3: File folder", line);
    } else {
        setup_step_fill(&out[MT_STEP_FILE_ROOT], MT_STEP_FILE_ROOT,
                        0, "Step 3: File folder",
                        "None chosen yet. Add a folder below: "
                        "with none, the file tools refuse every "
                        "call.");
    }

    /* Step 4: the listener. */
    if (srv->listen_enabled) {
        const char *host = (listen_host && listen_host[0])
                               ? listen_host
                               : "this machine's Tailscale address";
        snprintf(line, sizeof line,
                 "On: the bench can reach this machine at %s:%d "
                 "over Tailscale, and only with the pairing "
                 "token.", host, srv->listen_port);
        setup_step_fill(&out[MT_STEP_LISTENER], MT_STEP_LISTENER,
                        1, "Step 4: Listener", line);
    } else {
        setup_step_fill(&out[MT_STEP_LISTENER], MT_STEP_LISTENER,
                        0, "Step 4: Listener",
                        "Off: nothing outside this machine can "
                        "connect. Turn it on below, then press "
                        "Apply server setup.");
    }

    /* Step 5: the permission mode, explained in one sentence.
     * The mode is changed in the left rail, not here; the step
     * is informational, so it is never the thing standing
     * between the owner and "ready". */
    if (always_allow)
        setup_step_fill(&out[MT_STEP_PERMISSION_MODE],
                        MT_STEP_PERMISSION_MODE, 1,
                        "Step 5: Permission mode",
                        "Always-allow: tool calls run without "
                        "asking. That is this machine's current "
                        "mode; switch back to ask-first in the "
                        "left rail unless you mean it.");
    else
        setup_step_fill(&out[MT_STEP_PERMISSION_MODE],
                        MT_STEP_PERMISSION_MODE, 1,
                        "Step 5: Permission mode",
                        "Ask-first: every tool call asks you "
                        "before it runs, unless you have allowed "
                        "that exact call forever. Change the mode "
                        "in the left rail.");

    /* The verdict. */
    if (verdict) {
        verdict->config_ready = srv->token_set &&
                                srv->listen_enabled &&
                                srv->file_root_count > 0;
        verdict->ready = verdict->config_ready &&
                         server_connected;
        if (verdict->ready) {
            snprintf(verdict->line, sizeof verdict->line,
                     always_allow
                         ? "You are ready: the bench can connect "
                           "to this machine, and calls will run "
                           "without asking (the permission mode "
                           "is always-allow)."
                         : "You are ready: the bench can connect "
                           "to this machine, and every call will "
                           "ask you first.");
        } else if (verdict->config_ready) {
            snprintf(verdict->line, sizeof verdict->line,
                     "Setup is complete. Press Connect in the "
                     "left rail to start the server with these "
                     "settings.");
        } else {
            char missing[256] = "";
            if (!srv->token_set)
                snprintf(missing + strlen(missing),
                         sizeof missing - strlen(missing),
                         "%sgenerate a pairing token",
                         missing[0] ? ", " : "");
            if (srv->file_root_count == 0)
                snprintf(missing + strlen(missing),
                         sizeof missing - strlen(missing),
                         "%schoose a file folder",
                         missing[0] ? ", " : "");
            if (!srv->listen_enabled)
                snprintf(missing + strlen(missing),
                         sizeof missing - strlen(missing),
                         "%sturn the listener on and press Apply "
                         "server setup",
                         missing[0] ? ", " : "");
            snprintf(verdict->line, sizeof verdict->line,
                     "Still to do: %s.", missing);
        }
    }
}

void mt_settings_remote_status_line(const MtSettings *settings,
                                    const char *live_text,
                                    char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    if (!settings ||
        strcmp(settings->agent_transport, "remote") != 0) {
        copy_str(out, out_len,
                 "The local agent is selected, so remote chat "
                 "is not in use. These Remote settings apply "
                 "only when the transport is switched to "
                 "remote.");
        return;
    }
    copy_str(out, out_len, live_text ? live_text : "");
}

/* ---------- Server setup section (in-app setup) ----------
 * The view-side state over app/srvconf.c. The applied
 * snapshot is re-read from tether.conf, never remembered
 * from the view's own writes, so a hand edit to the file
 * (Cortana's, say) shows up here truthfully. */

const char MT_SRV_TOKEN_ONCE_TEXT[] =
    "This is the server pairing token. It will not be shown "
    "again. Give it to the client that will connect (for "
    "example the bench bridge) by a channel you choose; the "
    "server itself reads it from tether.conf on this "
    "machine, and it is written nowhere else.";

void mt_settings_clear_srv_token_once(MtSettingsView *view) {
    if (!view) return;
    memset(view->srv_token_once, 0, sizeof view->srv_token_once);
    view->srv_show_token_once = 0;
}

void mt_settings_view_srv_refresh(MtSettingsView *view) {
    if (!view) return;
    srvconf_read(&view->srv_applied);
    view->srv_listen_on = view->srv_applied.listen_enabled;
    snprintf(view->srv_port, sizeof view->srv_port, "%d",
             view->srv_applied.listen_port);
    view->srv_root_count = view->srv_applied.file_root_count;
    for (int i = 0; i < view->srv_root_count; i++)
        copy_str(view->srv_roots[i], sizeof view->srv_roots[i],
                 view->srv_applied.file_roots[i]);
    view->srv_root_selected = view->srv_root_count > 0 ? 0 : -1;
    view->srv_token_armed = 0;
}

int mt_settings_view_srv_add_root(MtSettingsView *view,
                                  const char *path) {
    if (!view) return 0;
    if (!path || !*path) {
        copy_str(view->srv_status, sizeof view->srv_status,
                 "No folder was chosen; the list is unchanged.");
        return 0;
    }
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        if (*p < ' ' || *p == 0x7F) {
            copy_str(view->srv_status, sizeof view->srv_status,
                     "That folder path carries control "
                     "characters; it was not added.");
            return 0;
        }
    }
    if (strlen(path) >= SRVCONF_PATH_MAX) {
        copy_str(view->srv_status, sizeof view->srv_status,
                 "That folder path is too long; it was not added.");
        return 0;
    }
    for (int i = 0; i < view->srv_root_count; i++) {
        if (strcmp(view->srv_roots[i], path) == 0) {
            view->srv_root_selected = i;
            copy_str(view->srv_status, sizeof view->srv_status,
                     "That folder is already in the list.");
            return 0;
        }
    }
    if (view->srv_root_count >= SRVCONF_MAX_ROOTS) {
        copy_str(view->srv_status, sizeof view->srv_status,
                 "At most 8 file roots; remove one before "
                 "adding another.");
        return 0;
    }
    copy_str(view->srv_roots[view->srv_root_count],
             sizeof view->srv_roots[view->srv_root_count], path);
    view->srv_root_selected = view->srv_root_count;
    view->srv_root_count++;
    copy_str(view->srv_status, sizeof view->srv_status,
             "Folder added to the list. Press Apply server "
             "setup to write it to tether.conf.");
    return 1;
}

/* The Remote section's live status line, refreshed on every
 * paint. On Windows the line is remote.c's current state,
 * rendered by remote_get_status_info + remote_status_text
 * (including the tools-leg sub-state, which is part of the
 * TOOLS_DOWN text). Verified on this branch: remote.h declares
 * remote_get_status_info only under _WIN32 (it lives in
 * remote.c's Win32 transport half), so the native bench build,
 * which has no remote transport running, says so plainly
 * instead of inventing a state. */
static void settings_remote_status_line(MtSettingsView *view) {
    /* Face pass: the line is the pure function's verdict on the
     * SELECTED transport (mt_settings_remote_status_line). With
     * the local agent selected it says so, and remote.c's state
     * is only ever shown when remote is actually selected: the
     * old unconditional line contradicted the transport field
     * above it whenever the chat token was unset. */
#ifdef _WIN32
    RemoteStatusInfo info;
    remote_get_status_info(&info);
    char live[512];
    remote_status_text(info.status, &info, live, sizeof live);
    mt_settings_remote_status_line(&view->settings, live,
                                   view->remote_status,
                                   sizeof view->remote_status);
#else
    mt_settings_remote_status_line(
        &view->settings,
        "Live remote status appears in the Windows app; no "
        "remote transport is running in this build.",
        view->remote_status, sizeof view->remote_status);
#endif
}

static MtSettingsClick view_save(MtSettingsView *view) {
    /* The show-once tokens never survive a save. */
    mt_settings_clear_token_once(view);
    mt_settings_clear_srv_token_once(view);
    if (!mt_settings_agent_mode_valid(view->settings.agent_mode)) {
        copy_str(view->status, sizeof view->status,
                 "Not saved: Agent mode must be oneshot or session.");
        return MT_SETTINGS_CLICK_SAVE_FAILED;
    }
    if (!mt_settings_transport_valid(view->settings.agent_transport)) {
        copy_str(view->status, sizeof view->status,
                 "Not saved: Transport must be local or remote.");
        return MT_SETTINGS_CLICK_SAVE_FAILED;
    }
    if (!mt_settings_remote_port_valid(view->settings.remote_port)) {
        copy_str(view->status, sizeof view->status,
                 "Not saved: Remote port must be a number from 1 to 65535.");
        return MT_SETTINGS_CLICK_SAVE_FAILED;
    }
    /* Transport switch guard (CHAT-SPAN 4.2): a transport change
     * while a turn is in flight writes nothing. turn_running is
     * the view field main.c sets from g_agent_running. */
    if (view->turn_running) {
        char stored[16];
        if (!mt_settings_get_agent_transport(stored, sizeof stored))
            copy_str(stored, sizeof stored, "local");
        if (strcmp(stored, view->settings.agent_transport) != 0) {
            copy_str(view->status, sizeof view->status,
                     "Stop the running turn before switching transports");
            return MT_SETTINGS_CLICK_SAVE_FAILED;
        }
    }
    if (view->settings.browser_profile[0] &&
        !mt_browser_profile_name_valid(view->settings.browser_profile)) {
        copy_str(view->status, sizeof view->status,
                 "Not saved: the browser profile name is not valid "
                 "(letters, digits, '-', '_' and '.'; no leading "
                 "or doubled '.').");
        return MT_SETTINGS_CLICK_SAVE_FAILED;
    }
    if (mt_settings_save(&view->settings)) {
        /* Refresh the read-only permission display after a save. */
        view->settings.permission_mode_known =
            mt_settings_read_permission_mode(view->settings.permission_mode,
                                           sizeof view->settings.permission_mode);
        copy_str(view->status, sizeof view->status,
                 "Saved to tether-app.conf through the app config.");
        return MT_SETTINGS_CLICK_SAVED;
    }
    copy_str(view->status, sizeof view->status,
             "Save failed: tether-app.conf could not be written.");
    return MT_SETTINGS_CLICK_SAVE_FAILED;
}

MtSettingsClick mt_settings_key(MtSettingsView *view, MtSettingsKey key) {
    if (!view) return MT_SETTINGS_CLICK_NONE;
    switch (key) {
        case MT_SETTINGS_KEY_TAB:
            view->focus = view->focus < 0 ? 0
                          : (view->focus + 1) % MT_FIELD_COUNT;
            return MT_SETTINGS_CLICK_FIELD;
        case MT_SETTINGS_KEY_SHIFT_TAB:
            view->focus = view->focus <= 0 ? MT_FIELD_COUNT - 1
                                           : view->focus - 1;
            return MT_SETTINGS_CLICK_FIELD;
        case MT_SETTINGS_KEY_ENTER:
            return view_save(view);
        case MT_SETTINGS_KEY_ESCAPE:
            view->focus = -1;
            return MT_SETTINGS_CLICK_NONE;
        default:
            return MT_SETTINGS_CLICK_NONE;
    }
}

static int in_rect(float px, float py, float x, float y, float w, float h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

MtSettingsClick mt_settings_click(MtSettingsView *view, float px, float py) {
    if (!view) return MT_SETTINGS_CLICK_NONE;
    if (in_rect(px, py, view->save_x, view->save_y, view->save_w, view->save_h))
        return view_save(view);
    if (in_rect(px, py, view->signin_x, view->signin_y,
                view->signin_w, view->signin_h)) {
        if (mt_signin_open()) {
            copy_str(view->status, sizeof view->status,
                     "Sign-in opened in your browser. Nothing returns "
                     "to the app yet.");
            return MT_SETTINGS_CLICK_SIGNIN;
        }
        copy_str(view->status, sizeof view->status,
                 "The browser could not be opened from here.");
        return MT_SETTINGS_CLICK_SIGNIN_FAILED;
    }
    if (in_rect(px, py, view->perm_x, view->perm_y, view->perm_w, view->perm_h))
        return MT_SETTINGS_CLICK_PERMISSIONS;
    /* Phase 4 appearance buttons: dark / light / system. */
    {
        static const char *const names[3] = { "dark", "light", "system" };
        for (int i = 0; i < 3; i++) {
            if (view->appr_w > 0 &&
                in_rect(px, py, view->appr_x[i], view->appr_y,
                        view->appr_w, view->appr_h)) {
                copy_str(view->settings.appearance,
                         sizeof view->settings.appearance, names[i]);
                mt_palette_save_appearance(i);
                copy_str(view->palette_status, sizeof view->palette_status,
                         i == 2 ? "Appearance: system (the app follows "
                                  "the Windows light/dark choice at "
                                  "startup and on Reload)."
                                : "Appearance changed; the window "
                                  "re-applies its palette now.");
                return MT_SETTINGS_CLICK_APPEARANCE;
            }
        }
    }
    if (view->palreload_w > 0 &&
        in_rect(px, py, view->palreload_x, view->palreload_y,
                view->palreload_w, view->palreload_h))
        return MT_SETTINGS_CLICK_APPEARANCE; /* window reloads + notes */
    /* Phase 4 keyboard rows and reset. */
    if (view->keyrow_w > 0) {
        for (int i = 0; i < MT_KEYACT_COUNT; i++) {
            if (in_rect(px, py, view->keyrow_x[i], view->keyrow_y[i],
                        view->keyrow_w, view->keyrow_h)) {
                view->key_capture = i;
                snprintf(view->key_status, sizeof view->key_status,
                         "Press the new combination for '%s' "
                         "(Esc cancels, Delete turns it Off).",
                         mt_keyact_name(i));
                return MT_SETTINGS_CLICK_KEYS;
            }
        }
        if (in_rect(px, py, view->keyreset_x, view->keyreset_y,
                    view->keyreset_w, view->keyreset_h)) {
            view->key_capture = -1;
            if (mt_keys_reset(&view->bindings))
                copy_str(view->key_status, sizeof view->key_status,
                         "Shortcuts are back to the shipped defaults (saved).");
            else
                copy_str(view->key_status, sizeof view->key_status,
                         "Shortcuts are back to the shipped defaults, "
                         "but saving to tether-app.conf failed.");
            return MT_SETTINGS_CLICK_KEYS;
        }
    }
    /* Phase 3 Remote: Generate mints a token into chat-token.txt
     * and shows it once; Replace writes the pasted value and
     * clears the field immediately. Both click kinds are the
     * signal main.c uses to restart the remote transport. */
    if (view->tokgen_w > 0 &&
        in_rect(px, py, view->tokgen_x, view->tokgen_y,
                view->tokgen_w, view->tokgen_h)) {
        char hex[64];
        if (mt_settings_mint_chat_token(hex, sizeof hex)) {
            copy_str(view->token_once, sizeof view->token_once, hex);
            view->show_token_once = 1;
            copy_str(view->status, sizeof view->status,
                     "A new chat pairing token was generated and "
                     "saved to chat-token.txt. It is shown once, "
                     "below.");
            return MT_SETTINGS_CLICK_TOKEN_GENERATED;
        }
        copy_str(view->status, sizeof view->status,
                 "The chat pairing token could not be generated "
                 "or written; nothing was changed.");
        return MT_SETTINGS_CLICK_NONE;
    }
    if (view->tokrep_w > 0 &&
        in_rect(px, py, view->tokrep_x, view->tokrep_y,
                view->tokrep_w, view->tokrep_h)) {
        if (mt_settings_replace_chat_token(view->token_replace)) {
            memset(view->token_replace, 0, sizeof view->token_replace);
            mt_settings_clear_token_once(view);
            copy_str(view->status, sizeof view->status,
                     "The chat pairing token was replaced in "
                     "chat-token.txt.");
            return MT_SETTINGS_CLICK_TOKEN_REPLACED;
        }
        copy_str(view->status, sizeof view->status,
                 "Paste a token into the Replace field first; "
                 "nothing was changed.");
        return MT_SETTINGS_CLICK_NONE;
    }
    /* Short-code pairing card (Step 2): Approve writes the
     * decision naming the code the card displayed; Deny
     * writes the denial. The server completes or ends the
     * pairing on its side; either way the fact is journaled
     * by app/pairing.c, and the status line says what
     * happened in the mechanism's own terms. */
    if (view->pair_appr_w > 0 &&
        in_rect(px, py, view->pair_appr_x, view->pair_appr_y,
                view->pair_appr_w, view->pair_appr_h)) {
        const MtPairRequest *req = pairing_current();
        if (req && pairing_approve()) {
            char msg[256];
            snprintf(msg, sizeof msg,
                     "Pairing approved for %s. The server is "
                     "handing that client its credential over "
                     "its connection now.", req->peer);
            copy_str(view->srv_status, sizeof view->srv_status,
                     msg);
            return MT_SETTINGS_CLICK_PAIR_APPROVED;
        }
        copy_str(view->srv_status, sizeof view->srv_status,
                 "The approval could not be written; the "
                 "pairing request may have expired.");
        return MT_SETTINGS_CLICK_NONE;
    }
    if (view->pair_deny_w > 0 &&
        in_rect(px, py, view->pair_deny_x, view->pair_deny_y,
                view->pair_deny_w, view->pair_deny_h)) {
        const MtPairRequest *req = pairing_current();
        if (req && pairing_deny()) {
            char msg[256];
            snprintf(msg, sizeof msg,
                     "Pairing denied for %s. The client was "
                     "refused and its connection closed.",
                     req->peer);
            copy_str(view->srv_status, sizeof view->srv_status,
                     msg);
            return MT_SETTINGS_CLICK_PAIR_DENIED;
        }
        copy_str(view->srv_status, sizeof view->srv_status,
                 "The denial could not be written; the pairing "
                 "request may have expired.");
        return MT_SETTINGS_CLICK_NONE;
    }
    /* Server setup: Generate mints the server pairing token
     * into tether.conf and shows it once. When a token is
     * already set (however it got there, a hand edit
     * included), the first click only arms the warning and
     * the second is the confirmed regeneration: a hand-set
     * token is never silently overwritten. */
    if (view->srv_tokgen_w > 0 &&
        in_rect(px, py, view->srv_tokgen_x, view->srv_tokgen_y,
                view->srv_tokgen_w, view->srv_tokgen_h)) {
        if (view->srv_applied.token_set && !view->srv_token_armed) {
            view->srv_token_armed = 1;
            copy_str(view->srv_status, sizeof view->srv_status,
                     "A pairing token is already set. "
                     "Generating a new one replaces it in "
                     "tether.conf and invalidates the old "
                     "token for every client that uses it. "
                     "Press Confirm regenerate to proceed.");
            return MT_SETTINGS_CLICK_NONE;
        }
        char hex[64];
        if (srvconf_mint_token(hex, sizeof hex)) {
            copy_str(view->srv_token_once,
                     sizeof view->srv_token_once, hex);
            view->srv_show_token_once = 1;
            view->srv_token_armed = 0;
            srvconf_read(&view->srv_applied);
            copy_str(view->srv_status, sizeof view->srv_status,
                     "A new server pairing token was generated "
                     "and written to tether.conf. It is shown "
                     "once, below.");
            return MT_SETTINGS_CLICK_SRV_TOKEN_GENERATED;
        }
        copy_str(view->srv_status, sizeof view->srv_status,
                 "The server pairing token could not be "
                 "generated or written; nothing was changed.");
        return MT_SETTINGS_CLICK_NONE;
    }
    if (view->srv_tokrep_w > 0 &&
        in_rect(px, py, view->srv_tokrep_x, view->srv_tokrep_y,
                view->srv_tokrep_w, view->srv_tokrep_h)) {
        /* The paste + click is itself the explicit act, as
         * with the chat token's Replace: no arm needed. */
        int empty = 1;
        for (const char *p = view->srv_token_replace; *p; p++)
            if (*p != ' ' && *p != '\t') { empty = 0; break; }
        if (srvconf_write_token(view->srv_token_replace)) {
            memset(view->srv_token_replace, 0,
                   sizeof view->srv_token_replace);
            mt_settings_clear_srv_token_once(view);
            view->srv_token_armed = 0;
            srvconf_read(&view->srv_applied);
            copy_str(view->srv_status, sizeof view->srv_status,
                     "The server pairing token was replaced "
                     "in tether.conf. Clients using the old "
                     "token will be refused until they carry "
                     "the new one.");
            return MT_SETTINGS_CLICK_SRV_TOKEN_REPLACED;
        }
        copy_str(view->srv_status, sizeof view->srv_status,
                 empty ? "Paste a token into the server "
                         "Replace field first; nothing was "
                         "changed."
                       : "That token was refused (empty, too "
                         "long, or carrying spaces or control "
                         "characters); nothing was changed.");
        return MT_SETTINGS_CLICK_NONE;
    }
    if (view->srv_listen_w > 0 &&
        in_rect(px, py, view->srv_listen_x, view->srv_listen_y,
                view->srv_listen_w, view->srv_listen_h)) {
        view->srv_listen_on = view->srv_listen_on ? 0 : 1;
        copy_str(view->srv_status, sizeof view->srv_status,
                 view->srv_listen_on
                     ? "The listener will be ON when you press "
                       "Apply server setup."
                     : "The listener will be OFF when you press "
                       "Apply server setup.");
        return MT_SETTINGS_CLICK_NONE;
    }
    if (view->srv_root_w > 0) {
        for (int i = 0; i < view->srv_root_count; i++) {
            if (in_rect(px, py, view->srv_root_x[i],
                        view->srv_root_y[i], view->srv_root_w,
                        view->srv_root_h)) {
                view->srv_root_selected = i;
                return MT_SETTINGS_CLICK_NONE;
            }
        }
    }
    if (view->srv_addroot_w > 0 &&
        in_rect(px, py, view->srv_addroot_x, view->srv_addroot_y,
                view->srv_addroot_w, view->srv_addroot_h))
        return MT_SETTINGS_CLICK_SRV_PICK_ROOT; /* window picks */
    if (view->srv_delroot_w > 0 &&
        in_rect(px, py, view->srv_delroot_x, view->srv_delroot_y,
                view->srv_delroot_w, view->srv_delroot_h)) {
        int sel = view->srv_root_selected;
        if (sel >= 0 && sel < view->srv_root_count) {
            for (int i = sel; i + 1 < view->srv_root_count; i++)
                copy_str(view->srv_roots[i],
                         sizeof view->srv_roots[i],
                         view->srv_roots[i + 1]);
            view->srv_root_count--;
            if (view->srv_root_selected >= view->srv_root_count)
                view->srv_root_selected = view->srv_root_count - 1;
            copy_str(view->srv_status, sizeof view->srv_status,
                     "Folder removed from the list. Press "
                     "Apply server setup to write the change.");
        } else {
            copy_str(view->srv_status, sizeof view->srv_status,
                     "Select a folder in the list first.");
        }
        return MT_SETTINGS_CLICK_NONE;
    }
    if (view->srv_apply_w > 0 &&
        in_rect(px, py, view->srv_apply_x, view->srv_apply_y,
                view->srv_apply_w, view->srv_apply_h)) {
        if (!mt_settings_remote_port_valid(view->srv_port)) {
            copy_str(view->srv_status, sizeof view->srv_status,
                     "Not applied: the listen port must be a "
                     "number from 1 to 65535.");
            return MT_SETTINGS_CLICK_NONE;
        }
        const char *roots[SRVCONF_MAX_ROOTS];
        for (int i = 0; i < view->srv_root_count; i++)
            roots[i] = view->srv_roots[i];
        if (srvconf_write_roots(roots, view->srv_root_count) &&
            srvconf_write_listen(view->srv_listen_on,
                                 atoi(view->srv_port))) {
            mt_settings_view_srv_refresh(view);
            copy_str(view->srv_status, sizeof view->srv_status,
                     "Server setup was written to tether.conf "
                     "(listener, port, and file roots). It "
                     "applies when the server next starts.");
            return MT_SETTINGS_CLICK_SRV_APPLIED;
        }
        copy_str(view->srv_status, sizeof view->srv_status,
                 "Server setup could not be fully written to "
                 "tether.conf; check the file and try again.");
        return MT_SETTINGS_CLICK_NONE;
    }
    for (int i = 0; i < MT_FIELD_COUNT; i++) {
        if (in_rect(px, py, view->field_x[i], view->field_y[i],
                    view->field_w[i], view->field_h[i])) {
            view->focus = i;
            if (i == MT_FIELD_TRANSPORT) {
                /* Two-state toggle: clicking switches the value;
                 * typing into the field also works, and Save
                 * validates through the model either way. */
                copy_str(view->settings.agent_transport,
                         sizeof view->settings.agent_transport,
                         strcmp(view->settings.agent_transport,
                                "remote") == 0 ? "local" : "remote");
            }
            if (i == MT_FIELD_MINIMIZE_TO_TRAY) {
                /* Two-state toggle, same discipline as the
                 * transport: clicking switches the value, and
                 * Save stores it normalized through the model.
                 * The window re-reads the key on every save, so
                 * the switch applies at once. */
                copy_str(view->settings.minimize_to_tray,
                         sizeof view->settings.minimize_to_tray,
                         mt_tray_flag_on(view->settings.minimize_to_tray)
                             ? "off" : "on");
            }
            return MT_SETTINGS_CLICK_FIELD;
        }
    }
    return MT_SETTINGS_CLICK_NONE;
}


/* ---------- Phase 4: key capture and palette note ---------- */

void mt_settings_note_palette_result(MtSettingsView *view,
                                     const char *plain_text) {
    if (!view) return;
    copy_str(view->palette_status, sizeof view->palette_status,
             plain_text ? plain_text : "");
}

MtSettingsClick mt_settings_capture_key(MtSettingsView *view,
                                        int ctrl, int alt, int shift,
                                        int vk) {
    if (!view || view->key_capture < 0) return MT_SETTINGS_CLICK_NONE;
    int action = view->key_capture;
    if (vk == 0x1B && !ctrl && !alt && !shift) { /* Esc cancels */
        view->key_capture = -1;
        copy_str(view->key_status, sizeof view->key_status,
                 "Rebind cancelled; the previous shortcut is unchanged.");
        return MT_SETTINGS_CLICK_KEYS;
    }
    char spec[128];
    if (vk == 0x2E && !ctrl && !alt && !shift) /* Delete = Off */
        copy_str(spec, sizeof spec, "Off");
    else
        mt_keys_spec_from_chord(ctrl, alt, shift, vk, spec, sizeof spec);
    char err[256];
    if (!mt_keys_set(&view->bindings, action, spec, err, sizeof err)) {
        copy_str(view->key_status, sizeof view->key_status, err);
        return MT_SETTINGS_CLICK_KEYS; /* stays armed: try another */
    }
    view->key_capture = -1;
    if (mt_keys_save(&view->bindings)) {
        char pretty[128];
        mt_keys_format(&view->bindings.b[action], pretty, sizeof pretty);
        snprintf(view->key_status, sizeof view->key_status,
                 "%s is now %s (saved).", mt_keyact_name(action), pretty);
    } else {
        copy_str(view->key_status, sizeof view->key_status,
                 "The new shortcut works now, but saving it to "
                 "tether-app.conf failed.");
    }
    return MT_SETTINGS_CLICK_KEYS;
}

/* Paint helpers: fixed-row layout so paint and the stored hit
 * regions always agree. */
#define ROW_LABEL_H 18.0f
#define ROW_FIELD_H 30.0f
#define ROW_GAP 10.0f
#define SECTION_GAP 22.0f

float mt_settings_paint_checklist_card(MtDraw *d, const MtCheckResult *results,
                                       int count, float x, float y, float w) {
    if (!d || !results || count <= 0) return 0.0f;
    /* First pass: measure, so the card fill can be painted before
     * any text (the draw layer paints in call order). */
    float detail_h[MT_CHECK_COUNT];
    float remedy_h[MT_CHECK_COUNT];
    float total = 12.0f + 20.0f + 6.0f;
    for (int i = 0; i < count; i++) {
        detail_h[i] = mt_measure_text(d, results[i].detail, w - 104.0f, 12.0f, 0);
        if (detail_h[i] < 15.0f) detail_h[i] = 15.0f;
        remedy_h[i] = 0.0f;
        total += 17.0f + detail_h[i] + 2.0f;
        if (!results[i].ok && results[i].remedy[0]) {
            remedy_h[i] = mt_measure_text(d, results[i].remedy, w - 104.0f, 12.0f, 0);
            if (remedy_h[i] < 15.0f) remedy_h[i] = 15.0f;
            total += remedy_h[i] + 6.0f;
        }
    }
    mt_draw_fill_round_rect(d, x, y, w, total, 10.0f, MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x, y, w, total, 10.0f, MT_PAL_BORDER, 1.0f);
    float cy = y + 12.0f;
    mt_draw_text(d, "FIRST RUN", x + 12.0f, cy, w - 24.0f, 16.0f,
                 11.0f, MT_PAL_ACCENT, 1);
    cy += 20.0f;
    for (int i = 0; i < count; i++) {
        const MtCheckResult *r = &results[i];
        MtColor mark = r->ok ? MT_PAL_OK
                       : (r->blocking ? MT_PAL_BAD : MT_PAL_WARN);
        mt_draw_text(d, r->ok ? "OK" : "MISSING", x + 12.0f, cy, 64.0f,
                     16.0f, 11.0f, mark, 1);
        mt_draw_text(d, r->name, x + 80.0f, cy, w - 92.0f, 16.0f,
                     12.5f, MT_PAL_TEXT, 1);
        cy += 17.0f;
        mt_draw_text(d, r->detail, x + 80.0f, cy, w - 104.0f,
                     detail_h[i] + 2.0f, 12.0f, MT_PAL_TEXT_DIM, 0);
        cy += detail_h[i] + 2.0f;
        if (remedy_h[i] > 0.0f) {
            mt_draw_text(d, r->remedy, x + 80.0f, cy, w - 104.0f,
                         remedy_h[i] + 2.0f, 12.0f, MT_PAL_TEXT, 0);
            cy += remedy_h[i] + 6.0f;
        }
    }
    return total;
}

/* ---------- the setup wizard (face pass) ----------
 * The top of the Settings view: the five steps of
 * mt_setup_steps, with the srvconf surface's existing
 * controls under the step they belong to. Nothing here has
 * its own behavior: the buttons and fields are the same ones,
 * writing through the same paths (token buttons at once,
 * Apply for listen/port/roots), with the same hit rects the
 * click handler reads. Only the presentation changed: plain
 * steps and honest status lines where a config dump used to
 * be (JD's verdict on the old page, 2026-12-14: "really hard
 * to use"). */

static float wizard_step_line(MtDraw *d, const MtSetupStep *s,
                              float x, float cy, float w) {
    mt_draw_text(d, s->title, x, cy, w, ROW_LABEL_H, 12.0f,
                 MT_PAL_TEXT_DIM, 1);
    cy += ROW_LABEL_H;
    float lh = mt_measure_text(d, s->line, w, 12.0f, 0);
    if (lh < 15.0f) lh = 15.0f;
    mt_draw_text(d, s->line, x, cy, w, lh + 2.0f, 12.0f,
                 MT_PAL_TEXT, 0);
    cy += lh + 6.0f;
    return cy;
}

/* The short-code pairing card (pairing-ease), painted under
 * the Step 2 heading: the pending request from app/pairing.c,
 * polled here at paint like the srvconf snapshot, with the
 * Approve and Deny buttons whose rects the click handler
 * reads. No request pending: one dim line saying where the
 * card will appear, and the button rects stay zeroed. */
static float paint_pairing_card(MtDraw *d, MtSettingsView *view,
                                float x, float cy, float w) {
    view->pair_appr_w = 0.0f;
    view->pair_deny_w = 0.0f;
    pairing_poll();
    const MtPairRequest *req = pairing_current();
    if (!req) {
        const char *line =
            "No client is asking to pair right now. When one "
            "connects, its card appears here with the code to "
            "compare.";
        float lh = mt_measure_text(d, line, w, 12.0f, 0);
        if (lh < 15.0f) lh = 15.0f;
        mt_draw_text(d, line, x, cy, w, lh + 2.0f, 12.0f,
                     MT_PAL_TEXT_DIM, 0);
        return cy + lh + 6.0f;
    }
    char text[MT_PAIR_CARD_BUF];
    pairing_format_card(req, text, sizeof text);
    float th = mt_measure_text(d, text, w - 20.0f, 12.0f, 0);
    if (th < 15.0f) th = 15.0f;
    float box_h = 10.0f + th + 8.0f + 30.0f + 10.0f;
    mt_draw_fill_round_rect(d, x, cy, w, box_h, 8.0f,
                            MT_PAL_FIELD);
    mt_draw_stroke_round_rect(d, x, cy, w, box_h, 8.0f,
                              MT_PAL_BORDER_FOCUS, 1.0f);
    mt_draw_text(d, text, x + 10.0f, cy + 10.0f, w - 20.0f,
                 th + 2.0f, 12.0f, MT_PAL_TEXT, 0);
    float by = cy + 10.0f + th + 8.0f;
    view->pair_appr_x = x + 10.0f; view->pair_appr_y = by;
    view->pair_appr_w = 130.0f; view->pair_appr_h = 30.0f;
    mt_draw_fill_round_rect(d, x + 10.0f, by, 130.0f, 30.0f, 8.0f,
                            view->hover_pair_appr
                                ? MT_PAL_ACCENT_HOVER : MT_PAL_ACCENT);
    mt_draw_text(d, "Approve", x + 10.0f + 18.0f, by + 7.0f,
                 100.0f, 16.0f, 12.5f, MT_PAL_ON_ACCENT, 1);
    view->pair_deny_x = x + 10.0f + 142.0f; view->pair_deny_y = by;
    view->pair_deny_w = 100.0f; view->pair_deny_h = 30.0f;
    mt_draw_fill_round_rect(d, x + 10.0f + 142.0f, by, 100.0f,
                            30.0f, 8.0f,
                            view->hover_pair_deny ? MT_PAL_HOVER
                                                  : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x + 10.0f + 142.0f, by, 100.0f,
                              30.0f, 8.0f, MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, "Deny", x + 10.0f + 142.0f + 16.0f, by + 7.0f,
                 80.0f, 16.0f, 12.5f, MT_PAL_TEXT, 0);
    return cy + box_h + ROW_GAP;
}

static float paint_setup_wizard(MtDraw *d, MtSettingsView *view,
                                float x, float cy, float w) {
    /* The applied snapshot is re-read here, at paint, like
     * the chat token's presence in the field loop below: a
     * hand edit to tether.conf shows up truthfully. */
    srvconf_read(&view->srv_applied);
    MtSetupStep steps[MT_STEP_COUNT];
    MtSetupVerdict verdict;
    mt_setup_steps(&view->srv_applied,
                   view->settings.permission_mode,
                   view->settings.permission_mode_known,
                   view->server_connected, view->server_version,
                   view->settings.remote_host, steps, &verdict);

    mt_draw_text(d, "SET UP MUSE TETHER", x, cy, w, 16.0f,
                 11.0f, MT_PAL_TEXT_DIM, 1);
    cy += 20.0f;

    /* Step 1: the server (a status line; Connect is the rail's). */
    cy = wizard_step_line(d, &steps[MT_STEP_SERVER], x, cy, w);

    /* Step 2: pairing. The short-code card first (the primary
     * path), then the token controls under an Advanced
     * caption: Generate (with the regeneration arm), the
     * show-once box, Replace. */
    cy = wizard_step_line(d, &steps[MT_STEP_TOKEN], x, cy, w);
    cy = paint_pairing_card(d, view, x, cy, w);
    mt_draw_text(d, "Advanced: the pairing token itself, for a "
                    "client that carries it directly.",
                 x, cy, w, ROW_LABEL_H, 12.0f, MT_PAL_TEXT_DIM, 1);
    cy += ROW_LABEL_H + 2.0f;
    {
        const char *label = !view->srv_applied.token_set
                                ? "Generate token"
                            : view->srv_token_armed
                                ? "Confirm regenerate"
                                : "Regenerate token";
        view->srv_tokgen_x = x; view->srv_tokgen_y = cy;
        view->srv_tokgen_w = 220.0f; view->srv_tokgen_h = 30.0f;
        mt_draw_fill_round_rect(d, x, cy, 220.0f, 30.0f, 8.0f,
                                view->hover_srv_tokgen ? MT_PAL_HOVER
                                                       : MT_PAL_SURFACE);
        mt_draw_stroke_round_rect(d, x, cy, 220.0f, 30.0f, 8.0f,
                                  MT_PAL_BORDER, 1.0f);
        mt_draw_text(d, label, x + 16.0f, cy + 7.0f, 200.0f,
                     16.0f, 12.5f, MT_PAL_TEXT, 0);
        cy += 38.0f;
    }
    if (view->srv_token_armed) {
        const char *warn =
            "A token is already set. A new one replaces it in "
            "tether.conf and invalidates the old token for "
            "every client that uses it.";
        float wh = mt_measure_text(d, warn, w, 12.0f, 0);
        if (wh < 15.0f) wh = 15.0f;
        mt_draw_text(d, warn, x, cy, w, wh + 2.0f, 12.0f,
                     MT_PAL_WARN, 0);
        cy += wh + 6.0f;
    }
    if (view->srv_show_token_once) {
        float ih = mt_measure_text(d, MT_SRV_TOKEN_ONCE_TEXT, w,
                                   12.0f, 0);
        if (ih < 15.0f) ih = 15.0f;
        mt_draw_fill_round_rect(d, x, cy, w, 30.0f + ih + 10.0f,
                                8.0f, MT_PAL_FIELD);
        mt_draw_stroke_round_rect(d, x, cy, w,
                                  30.0f + ih + 10.0f, 8.0f,
                                  MT_PAL_BORDER, 1.0f);
        mt_draw_text(d, view->srv_token_once, x + 10.0f, cy + 7.0f,
                     w - 20.0f, 18.0f, 13.0f, MT_PAL_TEXT, 1);
        mt_draw_text(d, MT_SRV_TOKEN_ONCE_TEXT, x + 10.0f,
                     cy + 32.0f, w - 20.0f, ih + 2.0f, 12.0f,
                     MT_PAL_TEXT_DIM, 0);
        cy += 30.0f + ih + 10.0f + ROW_GAP;
    }
    mt_draw_text(d, k_field_labels[MT_FIELD_SRV_TOKEN_REPLACE],
                 x, cy, w, ROW_LABEL_H, 12.0f, MT_PAL_TEXT_DIM, 1);
    cy += ROW_LABEL_H;
    view->field_x[MT_FIELD_SRV_TOKEN_REPLACE] = x;
    view->field_y[MT_FIELD_SRV_TOKEN_REPLACE] = cy;
    view->field_w[MT_FIELD_SRV_TOKEN_REPLACE] = w;
    view->field_h[MT_FIELD_SRV_TOKEN_REPLACE] = ROW_FIELD_H;
    mt_draw_fill_round_rect(d, x, cy, w, ROW_FIELD_H, 8.0f, MT_PAL_FIELD);
    mt_draw_stroke_round_rect(d, x, cy, w, ROW_FIELD_H, 8.0f,
                              view->focus == MT_FIELD_SRV_TOKEN_REPLACE
                                  ? MT_PAL_BORDER_FOCUS : MT_PAL_BORDER,
                              1.0f);
    {
        char shown[260];
        copy_str(shown, sizeof shown, view->srv_token_replace);
        if (view->focus == MT_FIELD_SRV_TOKEN_REPLACE) {
            size_t n = strlen(shown);
            if (n + 1 < sizeof shown) {
                shown[n] = '|';
                shown[n + 1] = '\0';
            }
        }
        mt_draw_text(d, shown, x + 10.0f, cy + 7.0f, w - 20.0f,
                     18.0f, 13.0f, MT_PAL_TEXT, 0);
    }
    cy += ROW_FIELD_H + ROW_GAP;
    view->srv_tokrep_x = x; view->srv_tokrep_y = cy;
    view->srv_tokrep_w = 170.0f; view->srv_tokrep_h = 30.0f;
    mt_draw_fill_round_rect(d, x, cy, 170.0f, 30.0f, 8.0f,
                            view->hover_srv_tokrep ? MT_PAL_HOVER
                                                   : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x, cy, 170.0f, 30.0f, 8.0f,
                              MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, "Replace token", x + 18.0f, cy + 7.0f,
                 150.0f, 16.0f, 12.5f, MT_PAL_TEXT, 0);
    cy += 38.0f;

    /* Step 3: the file folder(s): the pending list, click to
     * select, Add folder (the window's picker), Remove. */
    cy = wizard_step_line(d, &steps[MT_STEP_FILE_ROOT], x, cy, w);
    view->srv_root_w = w;
    view->srv_root_h = 26.0f;
    if (view->srv_root_count == 0) {
        mt_draw_text(d, "No file roots in the list.",
                     x, cy, w, 16.0f, 12.0f, MT_PAL_TEXT_DIM, 0);
        cy += 20.0f;
    }
    for (int i = 0; i < view->srv_root_count; i++) {
        view->srv_root_x[i] = x;
        view->srv_root_y[i] = cy;
        mt_draw_fill_round_rect(d, x, cy, w, 26.0f, 6.0f,
                                i == view->srv_root_selected
                                    ? MT_PAL_FIELD : MT_PAL_SURFACE);
        mt_draw_stroke_round_rect(d, x, cy, w, 26.0f, 6.0f,
                                  i == view->srv_root_selected
                                      ? MT_PAL_BORDER_FOCUS
                                      : MT_PAL_BORDER,
                                  1.0f);
        mt_draw_text(d, view->srv_roots[i], x + 10.0f, cy + 5.0f,
                     w - 20.0f, 16.0f, 12.0f, MT_PAL_TEXT, 0);
        cy += 30.0f;
    }
    view->srv_addroot_x = x; view->srv_addroot_y = cy;
    view->srv_addroot_w = 170.0f; view->srv_addroot_h = 30.0f;
    mt_draw_fill_round_rect(d, x, cy, 170.0f, 30.0f, 8.0f,
                            view->hover_srv_addroot ? MT_PAL_HOVER
                                                    : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x, cy, 170.0f, 30.0f, 8.0f,
                              MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, "Add folder...", x + 18.0f, cy + 7.0f,
                 150.0f, 16.0f, 12.5f, MT_PAL_TEXT, 0);
    view->srv_delroot_x = x + 182.0f; view->srv_delroot_y = cy;
    view->srv_delroot_w = 190.0f; view->srv_delroot_h = 30.0f;
    mt_draw_fill_round_rect(d, x + 182.0f, cy, 190.0f, 30.0f, 8.0f,
                            view->hover_srv_delroot ? MT_PAL_HOVER
                                                    : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x + 182.0f, cy, 190.0f, 30.0f, 8.0f,
                              MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, "Remove selected", x + 182.0f + 16.0f,
                 cy + 7.0f, 170.0f, 16.0f, 12.5f, MT_PAL_TEXT, 0);
    cy += 38.0f;

    /* Step 4: the listener: toggle, port, and the Apply that
     * writes listen/port/roots to tether.conf. */
    cy = wizard_step_line(d, &steps[MT_STEP_LISTENER], x, cy, w);
    view->srv_listen_x = x; view->srv_listen_y = cy;
    view->srv_listen_w = 220.0f; view->srv_listen_h = 30.0f;
    mt_draw_fill_round_rect(d, x, cy, 220.0f, 30.0f, 8.0f,
                            view->hover_srv_listen ? MT_PAL_HOVER
                                                   : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x, cy, 220.0f, 30.0f, 8.0f,
                              MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, view->srv_listen_on ? "Listener: on"
                                        : "Listener: off",
                 x + 16.0f, cy + 7.0f, 200.0f, 16.0f, 12.5f,
                 MT_PAL_TEXT, 0);
    cy += 38.0f;
    mt_draw_text(d, k_field_labels[MT_FIELD_SRV_PORT],
                 x, cy, w, ROW_LABEL_H, 12.0f, MT_PAL_TEXT_DIM, 1);
    cy += ROW_LABEL_H;
    view->field_x[MT_FIELD_SRV_PORT] = x;
    view->field_y[MT_FIELD_SRV_PORT] = cy;
    view->field_w[MT_FIELD_SRV_PORT] = 220.0f;
    view->field_h[MT_FIELD_SRV_PORT] = ROW_FIELD_H;
    mt_draw_fill_round_rect(d, x, cy, 220.0f, ROW_FIELD_H, 8.0f,
                            MT_PAL_FIELD);
    mt_draw_stroke_round_rect(d, x, cy, 220.0f, ROW_FIELD_H, 8.0f,
                              view->focus == MT_FIELD_SRV_PORT
                                  ? MT_PAL_BORDER_FOCUS : MT_PAL_BORDER,
                              1.0f);
    {
        char shown[16];
        copy_str(shown, sizeof shown, view->srv_port);
        if (view->focus == MT_FIELD_SRV_PORT) {
            size_t n = strlen(shown);
            if (n + 1 < sizeof shown) {
                shown[n] = '|';
                shown[n + 1] = '\0';
            }
        }
        mt_draw_text(d, shown, x + 10.0f, cy + 7.0f, 200.0f,
                     18.0f, 13.0f, MT_PAL_TEXT, 0);
    }
    cy += ROW_FIELD_H + ROW_GAP;
    view->srv_apply_x = x; view->srv_apply_y = cy;
    view->srv_apply_w = 210.0f; view->srv_apply_h = 34.0f;
    mt_draw_fill_round_rect(d, x, cy, 210.0f, 34.0f, 8.0f,
                            view->hover_srv_apply ? MT_PAL_ACCENT_HOVER
                                                  : MT_PAL_ACCENT);
    mt_draw_text(d, "Apply server setup", x + 22.0f, cy + 9.0f,
                 180.0f, 18.0f, 13.0f, MT_PAL_ON_ACCENT, 1);
    cy += 42.0f;
    {
        float sh2 = mt_measure_text(d, view->srv_status, w,
                                    12.0f, 0);
        if (sh2 < 15.0f) sh2 = 15.0f;
        mt_draw_text(d, view->srv_status, x, cy, w, sh2 + 2.0f,
                     12.0f, MT_PAL_ACCENT, 0);
        cy += sh2 + 6.0f;
    }

    /* Step 5: the permission mode (informational; the rail
     * owns the switch), then the verdict. */
    cy = wizard_step_line(d, &steps[MT_STEP_PERMISSION_MODE],
                          x, cy, w);
    {
        float vh = mt_measure_text(d, verdict.line, w, 12.5f, 0);
        if (vh < 15.0f) vh = 15.0f;
        mt_draw_text(d, verdict.line, x, cy, w, vh + 2.0f,
                     12.5f, MT_PAL_ACCENT, 1);
        cy += vh + SECTION_GAP;
    }
    return cy;
}

float mt_settings_paint(MtDraw *d, MtSettingsView *view,
                        float x, float y, float w, float h) {
    (void)h; /* the coordinator scrolls using the returned height */
    if (!d || !view) return 0.0f;
    float cy = y;

    mt_draw_text(d, "Settings", x, cy, w, 24.0f, 17.0f, MT_PAL_TEXT, 1);
    cy += 28.0f;
    mt_draw_text(d, "Set up the tether in the five steps at the "
                    "top of this page, then press Connect in the "
                    "left rail. Everything below the steps, under "
                    "Advanced, is the raw settings as stored.",
                 x, cy, w, 32.0f, 12.0f, MT_PAL_TEXT_DIM, 0);
    cy += 36.0f;

    /* The setup wizard (face pass): the srvconf surface as
     * five plain steps. It writes tether.conf through the same
     * paths it always did; main.c reconnects a live local
     * tether so the running server reads the new configuration. */
    cy = paint_setup_wizard(d, view, x, cy, w);

    mt_draw_text(d, "ADVANCED", x, cy, w, 16.0f, 11.0f,
                 MT_PAL_TEXT_DIM, 1);
    cy += 20.0f;
    mt_draw_text(d, "The raw settings, saved through the app "
                    "config to tether-app.conf. The permission "
                    "mode below is the server's and is shown "
                    "read-only here.",
                 x, cy, w, 32.0f, 12.0f, MT_PAL_TEXT_DIM, 0);
    cy += 36.0f;

    settings_remote_status_line(view);
    for (int i = 0; i < MT_FIELD_COUNT; i++) {
        if (i == MT_FIELD_SRV_PORT || i == MT_FIELD_SRV_TOKEN_REPLACE)
            continue; /* the Server setup section paints these */
        if (i == MT_FIELD_TRANSPORT) {
            mt_draw_text(d, "REMOTE", x, cy, w, 16.0f, 11.0f,
                         MT_PAL_TEXT_DIM, 1);
            cy += 20.0f;
        }
        mt_draw_text(d, k_field_labels[i], x, cy, w, ROW_LABEL_H, 12.0f,
                     MT_PAL_TEXT_DIM, 1);
        cy += ROW_LABEL_H;
        view->field_x[i] = x;
        view->field_y[i] = cy;
        view->field_w[i] = w;
        view->field_h[i] = ROW_FIELD_H;
        mt_draw_fill_round_rect(d, x, cy, w, ROW_FIELD_H, 8.0f, MT_PAL_FIELD);
        mt_draw_stroke_round_rect(d, x, cy, w, ROW_FIELD_H, 8.0f,
                                  view->focus == i ? MT_PAL_BORDER_FOCUS
                                                   : MT_PAL_BORDER,
                                  1.0f);
        size_t cap = 0;
        const char *buf = mt_settings_field_buffer(view, (MtSettingsField)i, &cap);
        char shown[MT_SETTINGS_ARGS_MAX + 2];
        copy_str(shown, sizeof shown, buf ? buf : "");
        if (view->focus == i) {
            size_t n = strlen(shown);
            if (n + 1 < sizeof shown) {
                shown[n] = '|';
                shown[n + 1] = '\0';
            }
        }
        mt_draw_text(d, shown, x + 10.0f, cy + 7.0f, w - 20.0f, 18.0f,
                     13.0f, MT_PAL_TEXT, 0);
        cy += ROW_FIELD_H + ROW_GAP;
        if (i == MT_FIELD_REMOTE_HOST) {
            mt_draw_text(d, "use the address Tailscale reports",
                         x, cy, w, 15.0f, 11.5f, MT_PAL_TEXT_DIM, 0);
            cy += 19.0f;
        }
        if (i == MT_FIELD_REMOTE_CHATD_COMMAND) {
            /* Chat pairing token: a masked row (set / not set
             * only; the value is never drawn), the Generate
             * button, and the show-once box after a Generate. */
            mt_draw_text(d, mt_settings_chat_token_set()
                             ? "Chat pairing token: set"
                             : "Chat pairing token: not set",
                         x, cy, w, ROW_LABEL_H, 12.0f,
                         MT_PAL_TEXT_DIM, 1);
            cy += ROW_LABEL_H + 2.0f;
            view->tokgen_x = x; view->tokgen_y = cy;
            view->tokgen_w = 190.0f; view->tokgen_h = 30.0f;
            mt_draw_fill_round_rect(d, x, cy, 190.0f, 30.0f, 8.0f,
                                    view->hover_tokgen ? MT_PAL_HOVER
                                                       : MT_PAL_SURFACE);
            mt_draw_stroke_round_rect(d, x, cy, 190.0f, 30.0f, 8.0f,
                                      MT_PAL_BORDER, 1.0f);
            mt_draw_text(d, "Generate new token", x + 16.0f, cy + 7.0f,
                         170.0f, 16.0f, 12.5f, MT_PAL_TEXT, 0);
            cy += 38.0f;
            if (view->show_token_once) {
                float ih = mt_measure_text(d, MT_TOKEN_ONCE_TEXT, w,
                                           12.0f, 0);
                if (ih < 15.0f) ih = 15.0f;
                mt_draw_fill_round_rect(d, x, cy, w, 30.0f + ih + 10.0f,
                                        8.0f, MT_PAL_FIELD);
                mt_draw_stroke_round_rect(d, x, cy, w,
                                          30.0f + ih + 10.0f, 8.0f,
                                          MT_PAL_BORDER, 1.0f);
                /* Read-only and copyable: the window's text
                 * selection reads this same buffer. */
                mt_draw_text(d, view->token_once, x + 10.0f, cy + 7.0f,
                             w - 20.0f, 18.0f, 13.0f, MT_PAL_TEXT, 1);
                mt_draw_text(d, MT_TOKEN_ONCE_TEXT, x + 10.0f,
                             cy + 32.0f, w - 20.0f, ih + 2.0f, 12.0f,
                             MT_PAL_TEXT_DIM, 0);
                cy += 30.0f + ih + 10.0f + ROW_GAP;
            }
        }
        if (i == MT_FIELD_REMOTE_TOKEN_REPLACE) {
            view->tokrep_x = x; view->tokrep_y = cy;
            view->tokrep_w = 150.0f; view->tokrep_h = 30.0f;
            mt_draw_fill_round_rect(d, x, cy, 150.0f, 30.0f, 8.0f,
                                    view->hover_tokrep ? MT_PAL_HOVER
                                                       : MT_PAL_SURFACE);
            mt_draw_stroke_round_rect(d, x, cy, 150.0f, 30.0f, 8.0f,
                                      MT_PAL_BORDER, 1.0f);
            mt_draw_text(d, "Replace token", x + 18.0f, cy + 7.0f,
                         130.0f, 16.0f, 12.5f, MT_PAL_TEXT, 0);
            cy += 38.0f;
            /* Live status line: read-only, refreshed above on
             * every paint from remote.c's status. */
            mt_draw_text(d, "Remote status", x, cy, w, ROW_LABEL_H,
                         12.0f, MT_PAL_TEXT_DIM, 1);
            cy += ROW_LABEL_H;
            float rh = mt_measure_text(d, view->remote_status, w,
                                       12.0f, 0);
            if (rh < 15.0f) rh = 15.0f;
            mt_draw_text(d, view->remote_status, x, cy, w, rh + 2.0f,
                         12.0f, MT_PAL_TEXT, 0);
            cy += rh + ROW_GAP;
        }
    }

    /* Permission mode: display only, with the route to Area E. */
    view->perm_x = x;
    view->perm_y = cy;
    view->perm_w = w;
    view->perm_h = ROW_FIELD_H;
    mt_draw_fill_round_rect(d, x, cy, w, ROW_FIELD_H, 8.0f,
                            view->hover_perm ? MT_PAL_HOVER : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x, cy, w, ROW_FIELD_H, 8.0f, MT_PAL_BORDER, 1.0f);
    {
        char line[256];
        if (view->settings.permission_mode_known)
            snprintf(line, sizeof line,
                     "Permission mode (server, read-only): %s  -  change it in Permissions",
                     view->settings.permission_mode);
        else
            snprintf(line, sizeof line,
                     "Permission mode (server, read-only): ask-first (the server default; "
                     "no tether.conf value yet)  -  change it in Permissions");
        mt_draw_text(d, line, x + 10.0f, cy + 7.0f, w - 20.0f, 18.0f,
                     12.5f, MT_PAL_TEXT, 0);
    }
    cy += ROW_FIELD_H + SECTION_GAP;

    /* Save + Sign in buttons. */
    view->save_x = x; view->save_y = cy; view->save_w = 150.0f; view->save_h = 34.0f;
    mt_draw_fill_round_rect(d, x, cy, 150.0f, 34.0f, 8.0f,
                            view->hover_save ? MT_PAL_ACCENT_HOVER : MT_PAL_ACCENT);
    mt_draw_text(d, "Save settings", x + 22.0f, cy + 9.0f, 120.0f, 18.0f,
                 13.0f, MT_PAL_ON_ACCENT, 1);
    view->signin_x = x + 162.0f; view->signin_y = cy;
    view->signin_w = 150.0f; view->signin_h = 34.0f;
    mt_draw_fill_round_rect(d, x + 162.0f, cy, 150.0f, 34.0f, 8.0f,
                            view->hover_signin ? MT_PAL_HOVER : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x + 162.0f, cy, 150.0f, 34.0f, 8.0f,
                              MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, "Sign in", x + 162.0f + 48.0f, cy + 9.0f, 80.0f, 18.0f,
                 13.0f, MT_PAL_TEXT, 1);
    cy += 42.0f;
    {
        float th = mt_measure_text(d, view->status, w, 12.0f, 0);
        if (th < 15.0f) th = 15.0f;
        mt_draw_text(d, view->status, x, cy, w, th + 2.0f, 12.0f,
                     MT_PAL_ACCENT, 0);
        cy += th + 6.0f;
        float sh = mt_measure_text(d, MT_SIGNIN_TEXT, w, 12.0f, 0);
        if (sh < 15.0f) sh = 15.0f;
        mt_draw_text(d, MT_SIGNIN_TEXT, x, cy, w, sh + 2.0f, 12.0f,
                     MT_PAL_TEXT_DIM, 0);
        cy += sh + SECTION_GAP;
    }

    /* First-run checklist, permanently at home here. */
    if (view->check_count > 0) {
        cy += mt_settings_paint_checklist_card(d, view->checks,
                                               view->check_count, x, cy, w);
        cy += SECTION_GAP;
    }

    /* Phase 4 (F-38/U-16): appearance + palette file. */
    mt_draw_text(d, "APPEARANCE", x, cy, w, 16.0f, 11.0f, MT_PAL_TEXT_DIM, 1);
    cy += 20.0f;
    {
        static const char *const labels[3] = { "Dark", "Light", "System" };
        int cur = mt_appearance_parse(view->settings.appearance);
        view->appr_y = cy; view->appr_w = 110.0f; view->appr_h = 30.0f;
        for (int i = 0; i < 3; i++) {
            float bx = x + (float)i * 118.0f;
            view->appr_x[i] = bx;
            mt_draw_fill_round_rect(d, bx, cy, 110.0f, 30.0f, 8.0f,
                                    cur == i ? MT_PAL_ACCENT : MT_PAL_SURFACE);
            mt_draw_stroke_round_rect(d, bx, cy, 110.0f, 30.0f, 8.0f,
                                      MT_PAL_BORDER, 1.0f);
            mt_draw_text(d, labels[i], bx + 12.0f, cy + 7.0f, 90.0f, 16.0f,
                         12.5f, cur == i ? MT_PAL_ON_ACCENT : MT_PAL_TEXT, 1);
        }
        cy += 38.0f;
        view->palreload_x = x; view->palreload_y = cy;
        view->palreload_w = 170.0f; view->palreload_h = 30.0f;
        mt_draw_fill_round_rect(d, x, cy, 170.0f, 30.0f, 8.0f,
                                view->hover_palreload ? MT_PAL_HOVER : MT_PAL_SURFACE);
        mt_draw_stroke_round_rect(d, x, cy, 170.0f, 30.0f, 8.0f, MT_PAL_BORDER, 1.0f);
        mt_draw_text(d, "Reload palette file", x + 14.0f, cy + 7.0f, 150.0f,
                     16.0f, 12.5f, MT_PAL_TEXT, 0);
        cy += 38.0f;
        float ph2 = mt_measure_text(d, view->palette_status, w, 12.0f, 0);
        if (ph2 < 15.0f) ph2 = 15.0f;
        mt_draw_text(d, view->palette_status, x, cy, w, ph2 + 2.0f, 12.0f,
                     MT_PAL_TEXT_DIM, 0);
        cy += ph2 + SECTION_GAP;
    }

    /* Phase 4 (F-43): keyboard shortcuts, rebindable. The rows
     * show the live bindings the window dispatches from, not the
     * shipped table; the shipped table is the Reset target. */
    mt_draw_text(d, "KEYBOARD SHORTCUTS", x, cy, w, 16.0f, 11.0f,
                 MT_PAL_TEXT_DIM, 1);
    cy += 20.0f;
    view->keyrow_w = w; view->keyrow_h = 24.0f;
    for (int i = 0; i < MT_KEYACT_COUNT; i++) {
        view->keyrow_x[i] = x;
        view->keyrow_y[i] = cy;
        int armed = view->key_capture == i;
        if (armed)
            mt_draw_fill_round_rect(d, x, cy - 2.0f, w, 24.0f, 6.0f,
                                    MT_PAL_SURFACE);
        char spec[128];
        if (armed)
            copy_str(spec, sizeof spec, "press a key combination...");
        else
            mt_keys_format(&view->bindings.b[i], spec, sizeof spec);
        mt_draw_text(d, spec, x, cy, 190.0f, 16.0f, 12.5f,
                     armed ? MT_PAL_ACCENT : MT_PAL_TEXT, 1);
        mt_draw_text(d, mt_keyact_name(i), x + 200.0f, cy, w - 200.0f,
                     16.0f, 12.5f, MT_PAL_TEXT_DIM, 0);
        cy += 26.0f;
    }
    {
        float kh = mt_measure_text(d, view->key_status, w, 12.0f, 0);
        if (kh < 15.0f) kh = 15.0f;
        mt_draw_text(d, view->key_status, x, cy, w, kh + 2.0f, 12.0f,
                     MT_PAL_ACCENT, 0);
        cy += kh + 8.0f;
    }
    view->keyreset_x = x; view->keyreset_y = cy;
    view->keyreset_w = 190.0f; view->keyreset_h = 30.0f;
    mt_draw_fill_round_rect(d, x, cy, 190.0f, 30.0f, 8.0f,
                            view->hover_keyreset ? MT_PAL_HOVER : MT_PAL_SURFACE);
    mt_draw_stroke_round_rect(d, x, cy, 190.0f, 30.0f, 8.0f, MT_PAL_BORDER, 1.0f);
    mt_draw_text(d, "Reset to defaults", x + 16.0f, cy + 7.0f, 160.0f, 16.0f,
                 12.5f, MT_PAL_TEXT, 0);
    cy += 38.0f;
    return cy - y;
}
