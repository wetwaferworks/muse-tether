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
    /* Phase 4 (F-12): selected browser profile name ("" = the
     * browser's default profile), loaded and stored through
     * app/browser_panel.h. */
    char browser_profile[64];
    /* Display only: read from the server's tether.conf. Empty when
     * the file or key is absent; permission_mode_known is then 0 and
     * the server's documented default (ask-first) applies. */
    char permission_mode[MT_SETTINGS_PERM_MAX];
    int permission_mode_known;
} MtSettings;

/* Load every field through app/config.h (and tether.conf for the
 * permission mode). Missing keys load as empty strings, except
 * agent_mode and voice_wake, which load their section 4/6 defaults
 * ("oneshot", "tether"). Always returns 1. */
int mt_settings_load(MtSettings *out);

/* Save the five editable fields through app/config.h. An invalid
 * agent_mode is refused (nothing is written). Returns 1 when every
 * write succeeded. Saving never touches tether.conf. */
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

/* Run all checks in id order. Returns the count written (<= max). */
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
 * for the current directory. eagle_model_dir may be NULL. */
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
    MT_ACTION_PUSH_TO_TALK,   /* Ctrl+Alt+Space (with Area B) */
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
    MT_VIEW_COUNT = 7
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
    MT_FIELD_PALETTE_FILE,
    /* Phase 4 (F-12): the browser profile selection. Its value
     * is stored through app/browser_panel.h, not as a plain
     * settings field; the buffer mirrors the stored selection. */
    MT_FIELD_BROWSER_PROFILE,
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
    MT_SETTINGS_CLICK_KEYS          /* bindings changed or capture
                                       state changed; already saved */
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
} MtSettingsView;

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
