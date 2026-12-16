/* settings.h - Area F: settings model, first-run checks, sign-in,
 * shortcuts, and the Settings view surface.
 *
 * docs/BUILD-OUT.md section 11 is normative for this module.
 *
 * Layering, on purpose:
 *  - The settings model is typed getters/setters over app/config.h
 *    (the single pen for tether-app.conf). Nobody here parses that
 *    file privately.
 *  - The permission mode is READ from the server's tether.conf and
 *    displayed. The write path is Area E's pen (section 10/11):
 *    this module never writes tether.conf.
 *  - The Server setup section of the view is the one exception
 *    that proves the division: it writes the server-setup keys
 *    (pairing_token, listen, listen_port, file_root) through
 *    app/srvconf.h, the module that owns those keys. The
 *    settings model below still never touches the file.
 *  - Every first-run check is a pure function of an MtFirstRunProbes
 *    snapshot returning ok / missing / remedy text. Filling the
 *    snapshot from the filesystem is a separate, thin step, and the
 *    parts that need Windows APIs (Tailscale service, opening the
 *    browser) sit behind the platform seam at the bottom of
 *    settings.c. The ok/missing/remedy logic itself is platform-
 *    neutral and natively unit-tested on the bench.
 *  - The Settings view follows the panel discipline of section 9:
 *    paint / click / key functions over an explicit state struct,
 *    drawing only through draw.h, colors only from palette.h.
 */
#ifndef MUSE_TETHER_SETTINGS_H
#define MUSE_TETHER_SETTINGS_H

#include <stddef.h>

#include "draw.h"
#include "keys.h"
#include "remote.h" /* RemoteStatusInfo, remote_status_text, and
                     * (Win32 only) remote_get_status_info */
#include "srvconf.h" /* MtSrvConf: the Server setup section's
                      * applied-state snapshot */

/* ---------- settings model ---------- */

#define MT_SETTINGS_PATH_MAX 1024
#define MT_SETTINGS_CMD_MAX 512
#define MT_SETTINGS_ARGS_MAX 1024
#define MT_SETTINGS_MODE_MAX 32
#define MT_SETTINGS_WAKE_MAX 64
#define MT_SETTINGS_PERM_MAX 32

typedef struct {
    char repo_dir[MT_SETTINGS_PATH_MAX];
    char agent_command[MT_SETTINGS_CMD_MAX];
    char agent_args[MT_SETTINGS_ARGS_MAX];
    char agent_mode[MT_SETTINGS_MODE_MAX];   /* "oneshot" | "session" */
    char voice_wake[MT_SETTINGS_WAKE_MAX];
    /* Phase 4 (F-38/U-16): appearance choice and palette file,
     * persisted through the same config keys palette_file.h uses. */
    char appearance[MT_SETTINGS_MODE_MAX]; /* dark | light | system */
    char palette_file[MT_SETTINGS_PATH_MAX];
    /* Phase 3 Remote section (docs/CHAT-SPAN.md sections 4.2 and
     * 4.5; docs/integration-remote.md, settings hooks). The chat
     * pairing token is NOT a field here and never a config key:
     * it lives only in <data dir>/chat-token.txt (see the token
     * surface below). */
    char agent_transport[16];      /* "local" | "remote" */
    char remote_target[128];       /* endpoint_id expected */
    char remote_host[64];          /* this machine's tailnet IPv4 */
    char remote_port[8];           /* text; validated 1..65535 */
    char remote_chatd_command[MT_SETTINGS_PATH_MAX];
    /* Phase 4 (F-12): selected browser profile name ("" = the
     * browser's default profile), loaded and stored through
     * app/browser_panel.h. */
    char browser_profile[64];
    /* App shell: the minimize_to_tray config key, normalized
     * to "on" or "off" at load and at save (parsed with
     * mt_tray_flag_on, app/tray.h: any on-spelling loads as
     * "on", anything else as "off"). Off is the plain taskbar
     * minimize; on sends minimize to the system tray. */
    char minimize_to_tray[8];
    /* Display only: read from the server's tether.conf. Empty when
     * the file or key is absent; permission_mode_known is then 0 and
     * the server's documented default (ask-first) applies. */
    char permission_mode[MT_SETTINGS_PERM_MAX];
    int permission_mode_known;
} MtSettings;

/* Load every field through app/config.h (and tether.conf for the
 * permission mode). Missing keys load as empty strings, except
 * agent_mode and voice_wake, which load their section 4/6 defaults
 * ("oneshot", "tether"), and the Remote fields, which load their
 * section 4.2 defaults (agent_transport "local", remote_target
 * "bench", remote_port "8738"; remote_host and
 * remote_chatd_command default empty). minimize_to_tray loads
 * normalized: "on" when the stored key parses on through
 * mt_tray_flag_on, "off" otherwise (including absent). Always
 * returns 1. */
int mt_settings_load(MtSettings *out);

/* Save the editable fields through app/config.h. An invalid
 * agent_mode, agent_transport, or remote_port is refused (nothing
 * is written, mirroring the agent_mode rule). Returns 1 when
 * every write succeeded. Saving never touches tether.conf, and
 * never writes the chat pairing token anywhere. */
int mt_settings_save(const MtSettings *settings);

/* Typed accessors over app/config.h. Getters return 1 when the key
 * is present with a non-empty value (the raw config semantics);
 * setters return mt_config_set's result. */
int mt_settings_get_repo_dir(char *out, size_t out_len);
int mt_settings_set_repo_dir(const char *value);
int mt_settings_get_agent_command(char *out, size_t out_len);
int mt_settings_set_agent_command(const char *value);
int mt_settings_get_agent_args(char *out, size_t out_len);
int mt_settings_set_agent_args(const char *value);
int mt_settings_get_agent_mode(char *out, size_t out_len);
int mt_settings_set_agent_mode(const char *value);
int mt_settings_get_voice_wake(char *out, size_t out_len);
int mt_settings_set_voice_wake(const char *value);

/* 1 when value is a valid agent_mode ("oneshot" or "session"). */
int mt_settings_agent_mode_valid(const char *value);

/* Phase 3 Remote accessors, in the same style. The transport and
 * port setters validate like mt_settings_set_agent_mode: an
 * invalid value is refused (0, nothing written). */
int mt_settings_get_agent_transport(char *out, size_t out_len);
int mt_settings_set_agent_transport(const char *value);
int mt_settings_get_remote_target(char *out, size_t out_len);
int mt_settings_set_remote_target(const char *value);
int mt_settings_get_remote_host(char *out, size_t out_len);
int mt_settings_set_remote_host(const char *value);
int mt_settings_get_remote_port(char *out, size_t out_len);
int mt_settings_set_remote_port(const char *value);
int mt_settings_get_remote_chatd_command(char *out, size_t out_len);
int mt_settings_set_remote_chatd_command(const char *value);

/* 1 when value is a valid agent_transport ("local" or "remote"). */
int mt_settings_transport_valid(const char *value);
/* 1 when value is a valid remote_port: digits only, 1..65535. */
int mt_settings_remote_port_valid(const char *value);

/* ---------- chat pairing token (presence and write paths) ------
 * The token lives only in <data dir>/chat-token.txt. Presence is
 * the only read: the file exists and holds at least one
 * non-whitespace byte (the same computation remote.c makes). The
 * value is never read into a settings buffer; it crosses this
 * module only in the two write paths below and in the view's
 * show-once buffer after a Generate. It is never written to
 * tether-app.conf, app.journal, or any log. */

/* Presence at an explicit data dir (the testable core) or at the
 * data dir resolved through tether_data_dir (server/core.h). */
int mt_settings_chat_token_set_in(const char *data_dir);
int mt_settings_chat_token_set(void);

/* Generate path: mint 128 bits from the OS CSPRNG through the
 * platform seam (BCryptGenRandom on Windows, /dev/urandom on the
 * bench), hex-encode (32 chars), and write the result as the
 * single line of chat-token.txt (0600 where the OS offers it).
 * On success the hex is also copied to out_hex (needs 33 bytes)
 * so the view can show it once; returns 1. On any failure nothing
 * is written and 0 is returned. */
int mt_settings_mint_chat_token(char *out_hex, size_t out_len);

/* Replace path: write the given value (surrounding whitespace
 * trimmed; empty, over-long, or whitespace/control-bearing
 * values refused) as the single line of chat-token.txt, the
 * same way as the Generate path. Returns 1 on success. */
int mt_settings_replace_chat_token(const char *value);

/* The instruction text shown with the show-once token box. */
extern const char MT_TOKEN_ONCE_TEXT[];

/* ---------- setup wizard (face pass) ----------
 * The Settings view's top section presents setup as five plain
 * steps with honest status lines (JD's setup doctrine,
 * 2026-12-14: everything is set up inside the app, then
 * Connect). The model below is pure: it reads the applied
 * server-setup snapshot (srvconf), the permission mode, and the
 * app's live connection state, and produces the exact lines the
 * view paints. It decides nothing and writes nothing; the
 * controls under the step headings are the existing srvconf
 * surface, unchanged. */

typedef enum {
    MT_STEP_SERVER = 0,
    MT_STEP_TOKEN,
    MT_STEP_FILE_ROOT,
    MT_STEP_LISTENER,
    MT_STEP_PERMISSION_MODE,
    MT_STEP_COUNT
} MtSetupStepId;

typedef struct {
    MtSetupStepId id;
    int ok;           /* 1 when this step needs nothing more */
    char title[48];   /* "Step 2: Pairing token" */
    char line[384];   /* the status line, plain words */
} MtSetupStep;

typedef struct {
    int config_ready; /* token set, listener on, a root chosen */
    int ready;        /* config_ready and the server connected */
    char line[512];   /* the verdict line the wizard ends with */
} MtSetupVerdict;

/* Fill the five step lines and the verdict. perm_mode may be
 * NULL or unknown (perm_mode_known 0), in which case the
 * server's default, ask-first, is what the line reports.
 * server_version may be "" (not connected, or unknown).
 * listen_host is this machine's tailnet address when the owner
 * has one recorded (the remote_host setting); "" names it in
 * words instead. */
void mt_setup_steps(const MtSrvConf *srv, const char *perm_mode,
                    int perm_mode_known, int server_connected,
                    const char *server_version,
                    const char *listen_host,
                    MtSetupStep out[MT_STEP_COUNT],
                    MtSetupVerdict *verdict);

/* The Remote section's status line as a pure function of the
 * selected transport and the live status text (face pass). The
 * old line took remote.c's state unconditionally, so with the
 * local agent selected it still announced "Remote chat is
 * selected, but no endpoint is configured": a contradiction
 * with the transport field directly above it, in JD's
 * 2026-12-14 screenshot. Now: local selected says local is
 * selected and remote is not in use; remote selected shows the
 * live text unchanged. */
void mt_settings_remote_status_line(const MtSettings *settings,
                                    const char *live_text,
                                    char *out, size_t out_len);

/* Read permission_mode from a tether.conf at an explicit path
 * (the testable core) or from the server's data directory.
 * Returns 1 and fills out ("ask-first" / "always-allow") when the
 * key is present with a recognized value; 0 otherwise, with out
 * set to "". Read-only: neither function creates or writes a file. */
int mt_settings_read_permission_mode_from(const char *conf_path,
                                          char *out, size_t out_len);
int mt_settings_read_permission_mode(char *out, size_t out_len);

/* ---------- first-run checks ---------- */

typedef enum {
    MT_CHECK_SERVER_EXE = 0,
    MT_CHECK_AGENT_CONFIGURED,
    MT_CHECK_REPO_DIR,
    MT_CHECK_TAILSCALE,
    MT_CHECK_EAGLE_EAR,
    /* Phase 3 Remote checks (section 4.5): appended, and added
     * to mt_first_run_run's results ONLY when the probes say
     * agent_transport is "remote". All three are reported and
     * never blocking, so local mode is never held back by them
     * (in local mode they are not in the results at all). */
    MT_CHECK_REMOTE_TOKEN,
    MT_CHECK_REMOTE_CHATD,
    MT_CHECK_REMOTE_HOST,
    MT_CHECK_COUNT
} MtCheckId;

/* A snapshot of facts about the machine. The pure checks below
 * read only this struct, so tests inject facts directly. */
typedef struct {
    int server_exe_present;   /* tether-server.exe beside the app */
    const char *agent_command; /* may be NULL */
    const char *repo_dir;      /* may be NULL */
    int repo_dir_exists;
    int repo_is_git;           /* <repo_dir>/.git exists */
    int tailscale_present;     /* CLI answers OR service running */
    int eagle_dll_present;     /* Eagle Ear DLL found */
    int eagle_model_present;   /* Eagle Ear model found */
    /* Phase 3 Remote probes (section 4.5). agent_transport gates
     * the three remote checks: they are added to the results
     * only when it is "remote". remote_host points at the
     * settings value (the format check reads the string, never
     * the network). */
    const char *agent_transport; /* may be NULL (= local) */
    int chat_token_set;          /* chat-token.txt presence */
    int chatd_exe_present;       /* tether-chatd.exe beside the app,
                                    or at remote_chatd_command when
                                    that setting is non-empty */
    const char *remote_host;     /* may be NULL */
} MtFirstRunProbes;

typedef struct {
    MtCheckId id;
    int ok;        /* 1 pass, 0 missing/failing */
    int blocking;  /* 1: the checklist stays on Chat until this passes.
                      Eagle Ear is the only non-blocking check. */
    char name[64];
    char detail[256];  /* what was found, plain words */
    char remedy[512];  /* what to do when !ok; empty when ok */
} MtCheckResult;

/* The pure checks: one per first-run item. Each fills *out fully. */
void mt_check_server_exe(const MtFirstRunProbes *p, MtCheckResult *out);
void mt_check_agent_configured(const MtFirstRunProbes *p, MtCheckResult *out);
void mt_check_repo_dir(const MtFirstRunProbes *p, MtCheckResult *out);
void mt_check_tailscale(const MtFirstRunProbes *p, MtCheckResult *out);
void mt_check_eagle_ear(const MtFirstRunProbes *p, MtCheckResult *out);
/* The Phase 3 Remote checks. mt_check_remote_host is a FORMAT
 * check only (the value parses as an IPv4 address inside
 * 100.64.0.0/10); its name and detail say so plainly, and it
 * makes no reachability claim. */
void mt_check_remote_token(const MtFirstRunProbes *p, MtCheckResult *out);
void mt_check_remote_chatd(const MtFirstRunProbes *p, MtCheckResult *out);
void mt_check_remote_host(const MtFirstRunProbes *p, MtCheckResult *out);

/* Run the checks in id order: the five base checks always, then
 * the three Remote checks when the probes' agent_transport is
 * "remote". Returns the count written (<= max). */
int mt_first_run_run(const MtFirstRunProbes *p, MtCheckResult *out, int max);

/* 1 when every blocking check passes (the Chat checklist may hide);
 * non-blocking misses never hold it back. */
int mt_first_run_blocking_pass(const MtCheckResult *results, int count);
/* 1 when every check, blocking and reported alike, passes. */
int mt_first_run_all_pass(const MtCheckResult *results, int count);

/* Fill a probe snapshot from the filesystem (platform-neutral
 * stdio/stat parts) plus the platform seam for Tailscale and the
 * Eagle Ear locations. app_dir is the directory beside which
 * tether-server.exe and the Eagle Ear DLL are expected; pass ""
 * for the current directory. eagle_model_dir may be NULL or
 * empty: the probe then falls back to the engine's default
 * model location, <app_dir>/models/parakeet-tdt-0.6b-v2. Either
 * way eagle_model_present follows the engine loader's rules,
 * not mere folder existence: the folder must hold a weights
 * file (a name ending in .safetensors) and a tokenizer file
 * (a name ending in tokenizer.model). The
 * Remote probes are filled from the settings struct (its
 * agent_transport and remote_host strings are pointed at, not
 * copied: the snapshot is used while the caller's settings live,
 * exactly as repo_dir/agent_command point at the caller's
 * buffers) and from the chat-token presence computation. */
void mt_first_run_probe(MtFirstRunProbes *p, const char *app_dir,
                        const MtSettings *settings,
                        const char *eagle_model_dir,
                        char *repo_buf, size_t repo_buf_len,
                        char *agent_buf, size_t agent_buf_len);

/* 1 when a file (or directory) exists at path. Platform-neutral. */
int mt_settings_path_exists(const char *path);

/* ---------- sign-in ---------- */

#define MT_SIGNIN_URL "https://claude.ai/login"

/* The honest accompanying text, shown beside the Sign in button.
 * Sign-in happens in the browser; the app never handles
 * credentials, and nothing returns to the app yet (the OAuth
 * return flow is a later step, plan section 14). */
extern const char MT_SIGNIN_TEXT[];

/* Open MT_SIGNIN_URL in the system browser. Windows: ShellExecuteW.
 * Returns 1 when the browser was asked to open the page, 0 on any
 * other platform or on failure. The app never extracts tokens,
 * cookies, or saved passwords: a standing design ruling (plan
 * section 14), not a gap. */
int mt_signin_open(void);

/* ---------- shortcuts ---------- */

typedef enum {
    MT_ACTION_SEND = 0,       /* Ctrl+Enter */
    MT_ACTION_PUSH_TO_TALK,   /* Ctrl+Alt+Space dictation toggle
                                 (with Area B); the enum keeps its
                                 original name, the user-visible
                                 label is "Dictation toggle" */
    MT_ACTION_SWITCH_VIEW,    /* Ctrl+1..7; view field is the target */
    MT_ACTION_STOP_CANCEL     /* Esc (with Area A / armed shell) */
} MtShortcutAction;

/* View indices, in Ctrl+1..6 order (section 9's view switcher).
 * Integration reconciliation (coordinator, Area F landing): the
 * rail adopted Area D's recommendation of a sixth entry, Sessions,
 * between Chat and Files, so this enum gains MT_VIEW_SESSIONS and
 * the values now match the window's view indices exactly. */
enum {
    MT_VIEW_CHAT = 0,
    MT_VIEW_SESSIONS = 1,
    MT_VIEW_FILES = 2,
    MT_VIEW_JOURNAL = 3,
    MT_VIEW_ACTIVITY = 4,
    MT_VIEW_SETTINGS = 5,
    /* Phase 4 (U-07): the Browser view, appended so every
     * existing index keeps its meaning. */
    MT_VIEW_BROWSER = 6,
    /* The Tasks view, appended the same way. */
    MT_VIEW_TASKS = 7,
    MT_VIEW_COUNT = 8
};

typedef struct {
    const char *keys;    /* display text, e.g. "Ctrl+Enter" */
    const char *action_text; /* display text, e.g. "Send the message" */
    MtShortcutAction action;
    int view;            /* target view for MT_ACTION_SWITCH_VIEW, else -1 */
} MtShortcut;

/* The normative shortcut list (section 11), as data. The window
 * (coordinator's pen) and the Settings view both read this table;
 * neither keeps its own copy. */
int mt_shortcuts_count(void);
const MtShortcut *mt_shortcuts(void); /* array of mt_shortcuts_count() */
/* The shortcut at the given Ctrl+digit (1..6), or NULL. */
const MtShortcut *mt_shortcut_for_view_key(int digit);

/* ---------- Settings view surface ---------- */

typedef enum {
    MT_FIELD_REPO_DIR = 0,
    MT_FIELD_AGENT_COMMAND,
    MT_FIELD_AGENT_ARGS,
    MT_FIELD_AGENT_MODE,
    MT_FIELD_VOICE_WAKE,
    /* Phase 3 Remote section, after MT_FIELD_VOICE_WAKE per
     * docs/integration-remote.md. MT_FIELD_TRANSPORT is a
     * two-state toggle (clicking it switches local/remote; it
     * is also typeable, and Save validates it through the
     * model). MT_FIELD_REMOTE_TOKEN_REPLACE edits the view's
     * paste buffer only: it is not a settings field, is never
     * saved to tether-app.conf, and is cleared the moment a
     * Replace writes it to chat-token.txt. */
    MT_FIELD_TRANSPORT,
    MT_FIELD_REMOTE_TARGET,
    MT_FIELD_REMOTE_HOST,
    MT_FIELD_REMOTE_PORT,
    MT_FIELD_REMOTE_CHATD_COMMAND,
    MT_FIELD_REMOTE_TOKEN_REPLACE,
    MT_FIELD_PALETTE_FILE,
    /* Phase 4 (F-12): the browser profile selection. Its value
     * is stored through app/browser_panel.h, not as a plain
     * settings field; the buffer mirrors the stored selection. */
    MT_FIELD_BROWSER_PROFILE,
    /* In-app setup: the Server setup section's two text fields.
     * They are appended at the end so every existing index
     * keeps its meaning, and the main field loop does NOT paint
     * them: the Server setup section paints them itself (their
     * buffers live in the view, not in MtSettings, because both
     * belong to tether.conf through srvconf, not to
     * tether-app.conf). Focus, caret, and typing reach them
     * through the same field machinery as every other field. */
    MT_FIELD_SRV_PORT,
    MT_FIELD_SRV_TOKEN_REPLACE,
    /* App shell: the minimize_to_tray toggle. Appended at the
     * end like the server fields so every existing index keeps
     * its meaning; unlike them it IS painted by the main field
     * loop (at the foot of Advanced, after the browser
     * profile). Clicking it toggles the value like
     * MT_FIELD_TRANSPORT, and Save writes it through the
     * model; the window re-reads the key on every save, so the
     * toggle applies at once, not at next launch. */
    MT_FIELD_MINIMIZE_TO_TRAY,
    MT_FIELD_COUNT
} MtSettingsField;

typedef enum {
    MT_SETTINGS_CLICK_NONE = 0,
    MT_SETTINGS_CLICK_FIELD,        /* a field gained focus */
    MT_SETTINGS_CLICK_SAVED,        /* Save pressed; settings written */
    MT_SETTINGS_CLICK_SAVE_FAILED,  /* Save pressed; a write failed */
    MT_SETTINGS_CLICK_SIGNIN,       /* Sign in pressed (browser asked) */
    MT_SETTINGS_CLICK_SIGNIN_FAILED,
    MT_SETTINGS_CLICK_PERMISSIONS,  /* permission row pressed: the
                                       coordinator routes to Area E's
                                       surface; F never writes it */
    MT_SETTINGS_CLICK_APPEARANCE,   /* appearance or palette changed:
                                       the window re-applies its palette */
    MT_SETTINGS_CLICK_KEYS,         /* bindings changed or capture
                                       state changed; already saved */
    MT_SETTINGS_CLICK_TOKEN_GENERATED, /* a new chat pairing token was
                                       minted and written to
                                       chat-token.txt; the window
                                       restarts the remote transport
                                       (remote_shutdown + remote_connect)
                                       when it is active */
    MT_SETTINGS_CLICK_TOKEN_REPLACED,  /* the pasted chat pairing token
                                       was written to chat-token.txt;
                                       same restart signal as above */
    MT_SETTINGS_CLICK_SRV_TOKEN_GENERATED, /* a new server pairing
                                       token was minted and written
                                       to tether.conf; the window
                                       reconnects a live local
                                       tether so the server reads
                                       it (the server loads
                                       tether.conf at start) */
    MT_SETTINGS_CLICK_SRV_TOKEN_REPLACED,  /* the pasted server
                                       pairing token was written
                                       to tether.conf; same
                                       reconnect signal as above */
    MT_SETTINGS_CLICK_SRV_APPLIED,     /* Apply server setup wrote
                                       the listen/port/roots to
                                       tether.conf; same reconnect
                                       signal as above */
    MT_SETTINGS_CLICK_SRV_PICK_ROOT,   /* Add folder pressed: the
                                       window opens its folder
                                       picker and hands the chosen
                                       path back through
                                       mt_settings_view_srv_add_root */
    MT_SETTINGS_CLICK_PAIR_APPROVED,   /* a pending short-code
                                       pairing was approved on the
                                       wizard's pairing card; the
                                       decision file is written and
                                       the server completes the
                                       pairing on its side */
    MT_SETTINGS_CLICK_PAIR_DENIED      /* the pending pairing was
                                       denied on the card; the
                                       decision file is written */
} MtSettingsClick;

typedef enum {
    MT_SETTINGS_KEY_NONE = 0,
    MT_SETTINGS_KEY_TAB,
    MT_SETTINGS_KEY_SHIFT_TAB,
    MT_SETTINGS_KEY_ENTER,   /* same as pressing Save when a field is focused */
    MT_SETTINGS_KEY_ESCAPE   /* blur the focused field */
} MtSettingsKey;

typedef struct {
    MtSettings settings;
    int focus;               /* MtSettingsField, or -1 for none */
    char status[256];        /* last save / sign-in outcome, plain words */
    MtCheckResult checks[MT_CHECK_COUNT];
    int check_count;
    /* Hit regions from the most recent paint, in the same client
     * coordinates the paint received (main.c's discipline: rects
     * are recomputed every paint and clicks test the stored ones). */
    float field_x[MT_FIELD_COUNT], field_y[MT_FIELD_COUNT];
    float field_w[MT_FIELD_COUNT], field_h[MT_FIELD_COUNT];
    float save_x, save_y, save_w, save_h;
    float signin_x, signin_y, signin_w, signin_h;
    float perm_x, perm_y, perm_w, perm_h;
    int hover_save, hover_signin, hover_perm;
    /* Phase 4 surfaces (F-38 appearance/palette, F-43 keys). */
    MtKeyBindings bindings;
    int key_capture;         /* MT_KEYACT_* being rebound, or -1 */
    char key_status[256];    /* last rebind outcome, plain words */
    char palette_status[256];/* last palette load outcome, plain words */
    float appr_x[3], appr_y, appr_w, appr_h; /* dark/light/system */
    float palreload_x, palreload_y, palreload_w, palreload_h;
    float keyrow_x[MT_KEYACT_COUNT], keyrow_y[MT_KEYACT_COUNT];
    float keyrow_w, keyrow_h;
    float keyreset_x, keyreset_y, keyreset_w, keyreset_h;
    int hover_palreload, hover_keyreset, hover_appr;
    /* Phase 3 Remote section. turn_running is the transport
     * switch guard's plumbing (docs/integration-settings-remote.md):
     * main.c sets it from its g_agent_running before paint/save;
     * when it is 1 and a save would change agent_transport from
     * the stored value, the save writes nothing and the status
     * line reports "Stop the running turn before switching
     * transports". */
    int turn_running;
    /* Setup wizard: the app's live connection state, kept
     * current by main.c at every paint exactly like
     * turn_running (face pass). server_version is the connected
     * server's version string; empty when not connected. */
    int server_connected;
    char server_version[64];
    char token_replace[256]; /* paste buffer for Replace; never saved */
    char token_once[64];     /* the generated token, shown once */
    int show_token_once;     /* cleared on any save and by
                                mt_settings_clear_token_once, which
                                main.c calls on any view switch */
    char remote_status[512]; /* the live status line, refreshed on
                                every paint from remote.c's status */
    float tokgen_x, tokgen_y, tokgen_w, tokgen_h; /* Generate button */
    float tokrep_x, tokrep_y, tokrep_w, tokrep_h; /* Replace button */
    int hover_tokgen, hover_tokrep;
    /* Server setup section (in-app setup). srv_applied is the
     * state read back from tether.conf through srvconf; the
     * srv_listen_on / srv_port / srv_roots values are the
     * PENDING edits, seeded from srv_applied by
     * mt_settings_view_srv_refresh and written by the Apply
     * button (never by Save: these are tether.conf values,
     * not tether-app.conf ones). The token surface mirrors
     * the chat token's discipline: the value crosses the view
     * only in srv_token_once after a Generate, and the paste
     * buffer is cleared the moment a Replace writes it. */
    MtSrvConf srv_applied;
    int srv_listen_on;
    char srv_port[8];
    char srv_roots[SRVCONF_MAX_ROOTS][SRVCONF_PATH_MAX];
    int srv_root_count;
    int srv_root_selected;   /* index into srv_roots, or -1 */
    char srv_token_replace[256]; /* paste buffer; never saved */
    char srv_token_once[64];     /* the generated token, shown once */
    int srv_show_token_once;
    int srv_token_armed;     /* the regeneration warning is
                                armed: the next Generate click
                                is the confirmed one */
    char srv_status[256];    /* last server-setup outcome */
    float srv_tokgen_x, srv_tokgen_y, srv_tokgen_w, srv_tokgen_h;
    float srv_tokrep_x, srv_tokrep_y, srv_tokrep_w, srv_tokrep_h;
    float srv_listen_x, srv_listen_y, srv_listen_w, srv_listen_h;
    float srv_apply_x, srv_apply_y, srv_apply_w, srv_apply_h;
    float srv_addroot_x, srv_addroot_y, srv_addroot_w, srv_addroot_h;
    float srv_delroot_x, srv_delroot_y, srv_delroot_w, srv_delroot_h;
    float srv_root_x[SRVCONF_MAX_ROOTS], srv_root_y[SRVCONF_MAX_ROOTS];
    float srv_root_w, srv_root_h;
    int hover_srv_tokgen, hover_srv_tokrep, hover_srv_listen,
        hover_srv_apply, hover_srv_addroot, hover_srv_delroot;
    /* Short-code pairing (pairing-ease): the pending request's
     * card sits under the Step 2 heading in the wizard, with
     * these Approve / Deny button rects, recomputed every paint
     * like every other rect in this struct. The request itself
     * is app/pairing.c's state, polled at paint; the view keeps
     * only the geometry. */
    float pair_appr_x, pair_appr_y, pair_appr_w, pair_appr_h;
    float pair_deny_x, pair_deny_y, pair_deny_w, pair_deny_h;
    int hover_pair_appr, hover_pair_deny;
} MtSettingsView;

/* Clear the show-once token (buffer zeroed, flag dropped).
 * Called by the view itself on every save; main.c calls it on
 * any view switch, so the minted value never outlives the
 * Settings visit that generated it. */
void mt_settings_clear_token_once(MtSettingsView *view);

/* ---------- Server setup section (in-app setup) ---------- */

/* The instruction text shown with the server token's
 * show-once box. */
extern const char MT_SRV_TOKEN_ONCE_TEXT[];

/* Clear the server token's show-once state (buffer zeroed,
 * flag dropped). Same discipline as the chat token's:
 * called on every save, and by main.c on any view switch. */
void mt_settings_clear_srv_token_once(MtSettingsView *view);

/* Reload the applied snapshot from tether.conf and reseed
 * the pending edits (listen toggle, port text, roots list)
 * from it; the regeneration warning is disarmed. Called by
 * mt_settings_view_init and after a successful Apply. */
void mt_settings_view_srv_refresh(MtSettingsView *view);

/* Add a folder to the pending roots list (the window's
 * folder picker hands the chosen path here). Refuses an
 * empty or control-bearing path, a duplicate, and a ninth
 * root; the refusal reason lands in the section's status
 * line. Nothing is written: Apply writes the list.
 * Returns 1 when the folder was added. */
int mt_settings_view_srv_add_root(MtSettingsView *view,
                                  const char *path);

void mt_settings_view_init(MtSettingsView *view); /* loads settings */
/* Replace the checklist shown in the view (from mt_first_run_run). */
void mt_settings_view_set_checks(MtSettingsView *view,
                                 const MtCheckResult *results, int count);

/* Paint the whole Settings view into the content region
 * (x, y, w, h). Returns the height the content needs, so the
 * coordinator can scroll when it exceeds h. */
float mt_settings_paint(MtDraw *d, MtSettingsView *view,
                        float x, float y, float w, float h);

/* Paint only the first-run checklist card (for the Chat view: the
 * coordinator shows it until mt_first_run_blocking_pass is true).
 * Returns the height used. */
float mt_settings_paint_checklist_card(MtDraw *d,
                                       const MtCheckResult *results,
                                       int count,
                                       float x, float y, float w);

/* Click at client coordinates (same space as the last paint).
 * Edits focus and buttons; returns what happened. */
MtSettingsClick mt_settings_click(MtSettingsView *view, float px, float py);

/* One printable character (or backspace, codepoint 8, or delete,
 * codepoint 127) into the focused field. Returns 1 when consumed. */
int mt_settings_char(MtSettingsView *view, int codepoint);
/* A named key. Enter saves through mt_settings_save and updates
 * the status line, exactly like the Save button. */
MtSettingsClick mt_settings_key(MtSettingsView *view, MtSettingsKey key);

/* Phase 4 (F-43): feed a captured chord into the view while a
 * keyboard row is armed (key_capture >= 0). ctrl/alt/shift are the
 * modifier states, vk the Win32 virtual-key code. Esc with no
 * modifiers cancels the capture; Delete with no modifiers sets
 * the action to Off. Returns a MT_SETTINGS_CLICK_* value (KEYS
 * when anything changed or was reported). */
MtSettingsClick mt_settings_capture_key(MtSettingsView *view,
                                        int ctrl, int alt, int shift,
                                        int vk);
/* Phase 4 (F-38): ask the window to reload the palette file now
 * (the stated refresh action; the window also polls the file's
 * mtime on its palette timer). Sets palette_status. */
void mt_settings_note_palette_result(MtSettingsView *view,
                                     const char *plain_text);

/* The editable buffer behind a field (for tests and the window's
 * caret logic), or NULL for an out-of-range field. */
char *mt_settings_field_buffer(MtSettingsView *view, MtSettingsField field,
                               size_t *out_len);

#endif /* MUSE_TETHER_SETTINGS_H */
