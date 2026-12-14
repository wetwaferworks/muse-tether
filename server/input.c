/* input.c - see input.h and docs/OPENBOT-FEATURE-MAP.md row
 * F-01 (desktop control: mouse and keyboard).
 *
 * Order of operations for every acting tool here, following the
 * systools discipline: validate the arguments, build the gate
 * subject, set the journal summary, check the kill switch, check
 * the gate, check the local-hands yield, then act. The gate is
 * checked before any platform code runs, so in ask-first mode an
 * ungranted call is refused by the permission model and never
 * reaches the OS.
 *
 * Journaling is summary form only, and the F-01 journaling rule
 * is held without exception: typed content is never placed in a
 * summary, in result text, or anywhere the dispatch journal can
 * see it. A type_text summary carries the character count and,
 * on Windows, the foreground window's class and title. key_press
 * accepts a chord grammar of named keys only (see parse_chord),
 * so its subject names the action; free text cannot be spelled
 * through it, and password-shaped input therefore never reaches
 * a journal line through this tool class.
 *
 * The local-hands yield (Windows): GetLastInputInfo reports the
 * tick of the last LOCAL input event; injected SendInput events
 * do not advance it, which is what makes the comparison usable.
 * The state machine:
 * - A baseline tick is taken at the first gated call and
 *   refreshed after every remote action.
 * - A gated call that finds a newer local tick than the
 *   baseline does not act: the yield latches (state: yielded,
 *   with the latching tick recorded).
 * - While yielded, a call acts only when it is a fresh gated
 *   call AND the local tick has not advanced past the latching
 *   tick (the owner has stopped touching the machine); that
 *   call clears the yield and becomes the new baseline.
 * - Newer local input while yielded re-latches at the newer
 *   tick and the call does not act.
 * Honest limits: the check is per call, not continuous. A local
 * touch that lands DURING a single discrete action cannot
 * retract that action; it yields the NEXT call. The actions are
 * deliberately discrete and small (one move, one click, one
 * chord, one text run), so the exposure window is one action.
 * Tick counts wrap at about 49.7 days of uptime; a wrap reads
 * as local activity and yields once, which fails safe.
 * Non-Windows (the bench): there is no desktop and no local
 * input to detect; the yield state exists and is reported by
 * input_status as detection-unavailable, and every acting tool
 * answers honestly unavailable after the gate.
 *
 * The announcement state: announce_begin records the acting
 * tool's name, the UTC time, and bumps the action count before
 * the platform call; announce_end clears the acting name. The
 * last action's tool and time persist for input_status, which
 * is how the state is queryable today; the app's persistent
 * on-screen indicator renders this same state (coordinator
 * follow-up, docs/integration-phase4-input.md).
 *
 * Windows: SendInput and SetCursorPos. Non-Windows: honest
 * unavailable after the gate. Nothing is fabricated. */
#include "input.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define TYPE_TEXT_CAP 8192 /* bytes of UTF-8 per type_text call */
#define KEYS_SPEC_MAX 64   /* chars in a key_press chord spec */
#define CHORD_MAX 6        /* keys in one chord */

const char TETHER_INPUT_TOOLS_JSON[] = TETHER_INPUT_TOOLS_JSON_LITERAL;

int tether_input_register(void) { return 6; }

/* ---------------- shared state: announcement + yield -------- */

typedef struct {
    char active_tool[32];    /* tool acting right now, "" idle */
    char last_tool[32];      /* most recent acting tool */
    char last_action_utc[32];/* UTC time of the last action */
    unsigned long action_count;
    int yielded;             /* local hands hold precedence */
#ifdef _WIN32
    DWORD baseline_tick;     /* local-input tick at baseline */
    DWORD yield_tick;        /* local-input tick at the latch */
    int have_baseline;
#endif
} TetherInputState;

static TetherInputState g_input;

/* ---------------- gate / refusal helpers (systools shape) --- */

/* Run the generalized gate for a subject. On refusal the standard
 * permission text is in out and 0 is returned. */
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

/* The kill switch stops input like every tool. dispatch.c
 * refuses the whole connection before any tool runs when
 * tether.stop is present; this re-check is the tool layer's own
 * honor of the same switch, so a direct caller of this file is
 * stopped too. Returns 1 (and explains) when engaged. */
static int kill_switch_or_explain(TetherConfig *cfg, const char *tool,
                                  StrBuf *out) {
    if (!tether_kill_switch_engaged(cfg)) return 0;
    sb_printf(out,
              "%s: stopped. The kill switch (tether.stop) is present "
              "in the Muse Tether data directory, and input control "
              "is stopped like every tool until the owner removes it.",
              tool);
    return 1;
}

/* Defined in the announcement section below. */
static void announce_begin(const char *tool);
static void announce_end(void);

#ifndef _WIN32
static int unavailable(StrBuf *out, const char *tool) {
    /* The announcement helpers are called only on the Windows
     * action path; reference them here so this translation unit
     * is warning-clean on the bench too. */
    (void)announce_begin;
    (void)announce_end;
    sb_printf(out,
              "%s: unavailable on this machine (no Windows desktop "
              "session). This tool works against the Windows desktop "
              "on the workstation; this machine has none, and no "
              "input was injected.", tool);
    return 1;
}
#endif /* !_WIN32 */

/* ---------------- the local-hands yield --------------------- */

#ifdef _WIN32
/* Check the yield state before acting. Returns 1 when the call
 * may act. On a yield refusal the explanation is in out, the
 * summary gains the yield marker, and 0 is returned. */
static int yield_or_explain(const char *tool, const char *subject,
                            StrBuf *out, char *summary,
                            size_t summary_len) {
    LASTINPUTINFO lii;
    memset(&lii, 0, sizeof lii);
    lii.cbSize = sizeof lii;
    if (!GetLastInputInfo(&lii)) {
        /* The panic stop's sensor cannot be read. Do not invent
         * a yield; proceed, and let input_status say detection
         * is best-effort. (GetLastInputInfo has no documented
         * failure mode in practice.) */
        return 1;
    }
    DWORD local_tick = lii.dwTime;
    if (!g_input.have_baseline) {
        g_input.baseline_tick = local_tick;
        g_input.have_baseline = 1;
        return 1;
    }
    if (g_input.yielded) {
        if (local_tick != g_input.yield_tick) {
            /* More local input since the latch: stay yielded. */
            g_input.yield_tick = local_tick;
        } else {
            /* A fresh gated call, and the local hands have been
             * still since the latch: this call resumes. */
            g_input.yielded = 0;
            g_input.baseline_tick = local_tick;
            return 1;
        }
    } else if (local_tick != g_input.baseline_tick) {
        /* Local input landed since the baseline: latch. */
        g_input.yielded = 1;
        g_input.yield_tick = local_tick;
    } else {
        return 1;
    }
    if (summary)
        snprintf(summary, summary_len, "%s [yielded: local input]",
                 subject);
    sb_printf(out,
              "%s: remote input has yielded to local input. The "
              "owner's own mouse or keyboard was used, and local "
              "hands always win: this call did not act. Remote "
              "input resumes only through a fresh gated call once "
              "the local hands are still.", tool);
    return 0;
}

/* Refresh the baseline after a successful action. Injected
 * input does not advance GetLastInputInfo, so this re-reads the
 * same local tick unless the owner touched the machine during
 * the action, in which case the next call yields. */
static void yield_refresh_baseline(void) {
    LASTINPUTINFO lii;
    memset(&lii, 0, sizeof lii);
    lii.cbSize = sizeof lii;
    if (GetLastInputInfo(&lii)) {
        g_input.baseline_tick = lii.dwTime;
        g_input.have_baseline = 1;
    }
}
#endif /* _WIN32 */

/* ---------------- the announcement state -------------------- */

static void announce_begin(const char *tool) {
    snprintf(g_input.active_tool, sizeof g_input.active_tool,
             "%s", tool);
    snprintf(g_input.last_tool, sizeof g_input.last_tool,
             "%s", tool);
    tether_now_utc(g_input.last_action_utc,
                   sizeof g_input.last_action_utc);
    g_input.action_count++;
}

static void announce_end(void) {
    g_input.active_tool[0] = '\0';
}

/* ---------------- argument helpers -------------------------- */

/* An optional coordinate pair: both present or both absent. */
static int coord_pair(const Json *args, const char *tool,
                      int *has, long *x, long *y, StrBuf *out) {
    const Json *jx = json_get(args, "x");
    const Json *jy = json_get(args, "y");
    *has = 0;
    if (!jx && !jy) return 1;
    if (!jx || !jy || jx->type != JSON_NUMBER || jy->type != JSON_NUMBER) {
        sb_printf(out, "%s: 'x' and 'y' must be given together, "
                       "as numbers.", tool);
        return 0;
    }
    double dx = jx->number, dy = jy->number;
    if (dx < 0 || dx > 65535 || dy < 0 || dy > 65535 ||
        dx != (double)(long)dx || dy != (double)(long)dy) {
        sb_printf(out, "%s: coordinates must be whole numbers in "
                       "0..65535.", tool);
        return 0;
    }
    *has = 1;
    *x = (long)dx;
    *y = (long)dy;
    return 1;
}

static int coord_required(const Json *args, const char *tool,
                          long *x, long *y, StrBuf *out) {
    int has = 0;
    if (!coord_pair(args, tool, &has, x, y, out)) return 0;
    if (!has) {
        sb_printf(out, "%s: missing required arguments 'x' and 'y'.",
                  tool);
        return 0;
    }
    return 1;
}

/* ---------------- mouse_move -------------------------------- */

static int tool_mouse_move(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    long x = 0, y = 0;
    if (!coord_required(args, "mouse_move", &x, &y, out)) return 1;
    if (summary)
        snprintf(summary, summary_len, "mouse_move to (%ld, %ld)",
                 x, y);
    if (kill_switch_or_explain(cfg, "mouse_move", out)) return 1;
    if (!gate_or_explain(cfg, origin, "mouse_move", out)) return 1;
#ifndef _WIN32
    return unavailable(out, "mouse_move");
#else
    if (!yield_or_explain("mouse_move", "mouse_move", out,
                          summary, summary_len))
        return 1;
    announce_begin("mouse_move");
    int ok = SetCursorPos((int)x, (int)y) != 0;
    unsigned long err = GetLastError();
    announce_end();
    if (!ok) {
        sb_printf(out, "mouse_move: SetCursorPos failed "
                       "(Windows error %lu).", err);
        return 1;
    }
    yield_refresh_baseline();
    sb_printf(out, "mouse_move: pointer moved to (%ld, %ld). "
                   "Remote input was announced while it acted.",
              x, y);
    return 0;
#endif
}

/* ---------------- mouse_click ------------------------------- */

static int tool_mouse_click(TetherConfig *cfg, const char *origin,
                            const Json *args, StrBuf *out,
                            char *summary, size_t summary_len) {
    const char *button = json_get_string(args, "button", NULL);
    if (!button || !*button) {
        sb_puts(out, "mouse_click: missing required argument "
                     "'button' (one of: left, right, middle).");
        return 1;
    }
    int is_left = strcmp(button, "left") == 0;
    int is_right = strcmp(button, "right") == 0;
    int is_middle = strcmp(button, "middle") == 0;
    if (!is_left && !is_right && !is_middle) {
        sb_printf(out, "mouse_click: unknown button '%s' "
                       "(one of: left, right, middle).", button);
        return 1;
    }
    long x = 0, y = 0;
    int has = 0;
    if (!coord_pair(args, "mouse_click", &has, &x, &y, out))
        return 1;
    if (summary) {
        if (has)
            snprintf(summary, summary_len,
                     "mouse_click %s at (%ld, %ld)", button, x, y);
        else
            snprintf(summary, summary_len, "mouse_click %s", button);
    }
    if (kill_switch_or_explain(cfg, "mouse_click", out)) return 1;
    if (!gate_or_explain(cfg, origin, "mouse_click", out)) return 1;
#ifndef _WIN32
    return unavailable(out, "mouse_click");
#else
    if (!yield_or_explain("mouse_click", "mouse_click", out,
                          summary, summary_len))
        return 1;
    announce_begin("mouse_click");
    int ok = 1;
    unsigned long err = 0;
    if (has && !SetCursorPos((int)x, (int)y)) {
        ok = 0;
        err = GetLastError();
    }
    if (ok) {
        INPUT in[2];
        memset(in, 0, sizeof in);
        DWORD down = is_left ? MOUSEEVENTF_LEFTDOWN
                   : is_right ? MOUSEEVENTF_RIGHTDOWN
                              : MOUSEEVENTF_MIDDLEDOWN;
        DWORD up = is_left ? MOUSEEVENTF_LEFTUP
                 : is_right ? MOUSEEVENTF_RIGHTUP
                            : MOUSEEVENTF_MIDDLEUP;
        in[0].type = INPUT_MOUSE;
        in[0].mi.dwFlags = down;
        in[1].type = INPUT_MOUSE;
        in[1].mi.dwFlags = up;
        if (SendInput(2, in, sizeof(INPUT)) != 2) {
            ok = 0;
            err = GetLastError();
        }
    }
    announce_end();
    if (!ok) {
        sb_printf(out, "mouse_click: input injection failed "
                       "(Windows error %lu).", err);
        return 1;
    }
    yield_refresh_baseline();
    if (has)
        sb_printf(out, "mouse_click: clicked %s at (%ld, %ld). "
                       "Remote input was announced while it acted.",
                  button, x, y);
    else
        sb_printf(out, "mouse_click: clicked %s at the current "
                       "pointer position. Remote input was "
                       "announced while it acted.", button);
    return 0;
#endif
}

/* ---------------- mouse_scroll ------------------------------ */

static int tool_mouse_scroll(TetherConfig *cfg, const char *origin,
                             const Json *args, StrBuf *out,
                             char *summary, size_t summary_len) {
    const Json *jd = json_get(args, "delta");
    if (!jd || jd->type != JSON_NUMBER) {
        sb_puts(out, "mouse_scroll: missing required argument "
                     "'delta' (wheel notches, a number).");
        return 1;
    }
    double dd = jd->number;
    if (dd == 0 || dd != (double)(long)dd || dd < -100 || dd > 100) {
        sb_puts(out, "mouse_scroll: 'delta' must be a whole number "
                     "of notches in -100..100, never zero.");
        return 1;
    }
    long delta = (long)dd;
    long x = 0, y = 0;
    int has = 0;
    if (!coord_pair(args, "mouse_scroll", &has, &x, &y, out))
        return 1;
    if (summary) {
        if (has)
            snprintf(summary, summary_len,
                     "mouse_scroll delta %ld at (%ld, %ld)",
                     delta, x, y);
        else
            snprintf(summary, summary_len, "mouse_scroll delta %ld",
                     delta);
    }
    if (kill_switch_or_explain(cfg, "mouse_scroll", out)) return 1;
    if (!gate_or_explain(cfg, origin, "mouse_scroll", out)) return 1;
#ifndef _WIN32
    return unavailable(out, "mouse_scroll");
#else
    if (!yield_or_explain("mouse_scroll", "mouse_scroll", out,
                          summary, summary_len))
        return 1;
    announce_begin("mouse_scroll");
    int ok = 1;
    unsigned long err = 0;
    if (has && !SetCursorPos((int)x, (int)y)) {
        ok = 0;
        err = GetLastError();
    }
    if (ok) {
        INPUT in;
        memset(&in, 0, sizeof in);
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = (DWORD)(int)(delta * WHEEL_DELTA);
        if (SendInput(1, &in, sizeof(INPUT)) != 1) {
            ok = 0;
            err = GetLastError();
        }
    }
    announce_end();
    if (!ok) {
        sb_printf(out, "mouse_scroll: input injection failed "
                       "(Windows error %lu).", err);
        return 1;
    }
    yield_refresh_baseline();
    sb_printf(out, "mouse_scroll: scrolled %ld notch(es). Remote "
                   "input was announced while it acted.", delta);
    return 0;
#endif
}

/* ---------------- key_press --------------------------------- */

/* The chord grammar: tokens joined by '+', each token a NAMED
 * key from the table below, a function key f1..f24, or a single
 * letter/digit (a key, not text). A multi-character token that
 * is not a named key is refused, so a sequence of characters
 * (a password, a sentence) cannot be spelled through key_press;
 * that is what keeps the journaling rule true for this tool:
 * the subject names the action, never a secret. */
typedef struct { const char *name; int vk; int extended; } KeyName;

static const KeyName KEY_NAMES[] = {
    { "ctrl", 0x11, 0 }, { "control", 0x11, 0 },
    { "alt", 0x12, 0 }, { "shift", 0x10, 0 },
    { "win", 0x5B, 1 }, { "windows", 0x5B, 1 },
    { "enter", 0x0D, 0 }, { "return", 0x0D, 0 },
    { "esc", 0x1B, 0 }, { "escape", 0x1B, 0 },
    { "tab", 0x09, 0 }, { "space", 0x20, 0 },
    { "backspace", 0x08, 0 }, { "capslock", 0x14, 0 },
    { "delete", 0x2E, 1 }, { "del", 0x2E, 1 },
    { "insert", 0x2D, 1 }, { "ins", 0x2D, 1 },
    { "home", 0x24, 1 }, { "end", 0x23, 1 },
    { "pageup", 0x21, 1 }, { "pagedown", 0x22, 1 },
    { "up", 0x26, 1 }, { "down", 0x28, 1 },
    { "left", 0x25, 1 }, { "right", 0x27, 1 },
    { NULL, 0, 0 }
};

/* Virtual-key codes are the Windows VK_* values; naming them
 * numerically keeps this table readable on the bench, where the
 * values are never used (the tool answers unavailable). */

static int ci_equal(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return 1;
}

/* Resolve one token to a VK code. Returns 1 on success. */
static int key_token_vk(const char *tok, size_t len, int *vk,
                        int *extended) {
    *extended = 0;
    if (len == 1) {
        char c = tok[0];
        if (c >= 'a' && c <= 'z') { *vk = 'A' + (c - 'a'); return 1; }
        if (c >= 'A' && c <= 'Z') { *vk = c; return 1; }
        if (c >= '0' && c <= '9') { *vk = c; return 1; }
        return 0;
    }
    if ((tok[0] == 'f' || tok[0] == 'F') && len <= 3) {
        int n = 0;
        for (size_t i = 1; i < len; i++) {
            if (tok[i] < '0' || tok[i] > '9') return 0;
            n = n * 10 + (tok[i] - '0');
        }
        if (n >= 1 && n <= 24) { *vk = 0x70 + (n - 1); return 1; }
        return 0;
    }
    for (const KeyName *k = KEY_NAMES; k->name; k++) {
        if (strlen(k->name) == len && ci_equal(tok, k->name, len)) {
            *vk = k->vk;
            *extended = k->extended;
            return 1;
        }
    }
    return 0;
}

/* Parse a chord spec into VK codes. Returns the key count, or 0
 * with the reason in out. The spec is echoed in error text only
 * when it failed to parse as named keys; a parsed spec is the
 * gate subject, by the map's own ruling. */
static int parse_chord(const char *spec, int *vks, int *exts,
                       StrBuf *out) {
    int count = 0;
    const char *p = spec;
    for (;;) {
        const char *plus = strchr(p, '+');
        size_t len = plus ? (size_t)(plus - p) : strlen(p);
        /* Trim spaces around the token. */
        while (len && (*p == ' ' || *p == '\t')) { p++; len--; }
        while (len && (p[len - 1] == ' ' || p[len - 1] == '\t'))
            len--;
        if (len == 0) {
            sb_puts(out, "key_press: empty key in the chord "
                         "(check the '+' joins).");
            return 0;
        }
        if (count >= CHORD_MAX) {
            sb_printf(out, "key_press: a chord holds at most %d "
                           "keys.", CHORD_MAX);
            return 0;
        }
        if (!key_token_vk(p, len, &vks[count], &exts[count])) {
            sb_puts(out, "key_press: unknown key name in the "
                         "chord. key_press takes named keys only "
                         "(ctrl, alt, shift, enter, esc, tab, "
                         "space, arrows, f1..f24, or one letter or "
                         "digit key); free text is type_text's "
                         "job, and its content is never journaled.");
            return 0;
        }
        count++;
        if (!plus) break;
        p = plus + 1;
    }
    return count;
}

static int tool_key_press(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    const char *keys = json_get_string(args, "keys", NULL);
    if (!keys || !*keys) {
        sb_puts(out, "key_press: missing required argument 'keys' "
                     "(one chord of named keys, e.g. "
                     "'ctrl+shift+esc').");
        return 1;
    }
    if (strlen(keys) > KEYS_SPEC_MAX) {
        sb_printf(out, "key_press: the chord spec is over %d "
                       "characters. Refusing.", KEYS_SPEC_MAX);
        return 1;
    }
    int vks[CHORD_MAX], exts[CHORD_MAX];
    int count = parse_chord(keys, vks, exts, out);
    if (count == 0) return 1;

    char subject[KEYS_SPEC_MAX + 16];
    snprintf(subject, sizeof subject, "key_press %s", keys);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (kill_switch_or_explain(cfg, "key_press", out)) return 1;
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
#ifndef _WIN32
    (void)vks; (void)exts; (void)count;
    return unavailable(out, "key_press");
#else
    if (!yield_or_explain("key_press", subject, out,
                          summary, summary_len))
        return 1;
    announce_begin("key_press");
    INPUT in[CHORD_MAX * 2];
    memset(in, 0, sizeof in);
    for (int i = 0; i < count; i++) {
        in[i].type = INPUT_KEYBOARD;
        in[i].ki.wVk = (WORD)vks[i];
        if (exts[i]) in[i].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    }
    for (int i = 0; i < count; i++) {
        int j = count - 1 - i;
        in[count + i].type = INPUT_KEYBOARD;
        in[count + i].ki.wVk = (WORD)vks[j];
        in[count + i].ki.dwFlags = KEYEVENTF_KEYUP
            | (exts[j] ? KEYEVENTF_EXTENDEDKEY : 0);
    }
    UINT sent = SendInput((UINT)(count * 2), in, sizeof(INPUT));
    announce_end();
    if (sent != (UINT)(count * 2)) {
        sb_printf(out, "key_press: input injection failed "
                       "(Windows error %lu).",
                  (unsigned long)GetLastError());
        return 1;
    }
    yield_refresh_baseline();
    sb_printf(out, "key_press: pressed %s. Remote input was "
                   "announced while it acted.", keys);
    return 0;
#endif
}

/* ---------------- type_text --------------------------------- */

static int tool_type_text(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    const char *text = json_get_string(args, "text", NULL);
    if (!text) {
        sb_puts(out, "type_text: missing required argument 'text'.");
        return 1;
    }
    size_t nbytes = strlen(text);
    if (nbytes == 0) {
        sb_puts(out, "type_text: 'text' is empty; nothing to type.");
        return 1;
    }
    if (nbytes > TYPE_TEXT_CAP) {
        sb_printf(out, "type_text: %zu bytes is over the %d-byte "
                       "per-call cap. Refusing; split the text "
                       "across calls.", nbytes, TYPE_TEXT_CAP);
        return 1;
    }
    /* The subject and the summary carry the count only. The
     * content is never copied into either, here or anywhere. */
    char subject[64];
    snprintf(subject, sizeof subject, "type_text (%zu chars)",
             nbytes);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (kill_switch_or_explain(cfg, "type_text", out)) return 1;
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
#ifndef _WIN32
    return unavailable(out, "type_text");
#else
    if (!yield_or_explain("type_text", subject, out,
                          summary, summary_len))
        return 1;

    /* The target window, for the journal summary and the result:
     * class and title only, per the map. The text itself is
     * never placed in either. */
    char cls[128] = "";
    char title[512] = "";
    HWND fg = GetForegroundWindow();
    if (fg) {
        GetClassNameA(fg, cls, sizeof cls);
        GetWindowTextA(fg, title, sizeof title);
    }
    if (summary && cls[0]) {
        char full[640];
        snprintf(full, sizeof full, "%s -> class %s title %s",
                 subject, cls, title);
        tether_oneline(summary, summary_len, full, 180);
    }

    int wlen = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (wlen <= 1) {
        sb_puts(out, "type_text: the text could not be converted "
                     "to UTF-16.");
        return 1;
    }
    int units = wlen - 1; /* without the NUL */
    wchar_t *wtext = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    INPUT *in = (INPUT *)calloc((size_t)units * 2, sizeof(INPUT));
    if (!wtext || !in) {
        free(wtext);
        free(in);
        sb_puts(out, "type_text: out of memory.");
        return 1;
    }
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wtext, wlen);
    for (int i = 0; i < units; i++) {
        in[2 * i].type = INPUT_KEYBOARD;
        in[2 * i].ki.wScan = wtext[i];
        in[2 * i].ki.dwFlags = KEYEVENTF_UNICODE;
        in[2 * i + 1].type = INPUT_KEYBOARD;
        in[2 * i + 1].ki.wScan = wtext[i];
        in[2 * i + 1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    }
    announce_begin("type_text");
    UINT sent = SendInput((UINT)(units * 2), in, sizeof(INPUT));
    unsigned long err = GetLastError();
    announce_end();
    free(wtext);
    free(in);
    if (sent != (UINT)(units * 2)) {
        sb_printf(out, "type_text: input injection failed "
                       "(Windows error %lu).", err);
        return 1;
    }
    yield_refresh_baseline();
    if (cls[0])
        sb_printf(out, "type_text: typed %zu chars into the "
                       "foreground window (class %s, title %s). "
                       "The content was not journaled. Remote "
                       "input was announced while it acted.",
                  nbytes, cls, title);
    else
        sb_printf(out, "type_text: typed %zu chars. The content "
                       "was not journaled. Remote input was "
                       "announced while it acted.", nbytes);
    return 0;
#endif
}

/* ---------------- input_status ------------------------------ */

/* Read-only and ungated, in the machine_status shape: the
 * announcement and yield state, queryable through the tool
 * surface. Carries counts, names, and times only. */
static int tool_input_status(TetherConfig *cfg, StrBuf *out,
                             char *summary, size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "input_status");
    if (g_input.active_tool[0])
        sb_printf(out, "remote_input: live (%s acting)\n",
                  g_input.active_tool);
    else if (g_input.yielded)
        sb_puts(out, "remote_input: yielded to local input "
                     "(a fresh gated call resumes)\n");
    else
        sb_puts(out, "remote_input: idle\n");
    if (g_input.last_tool[0])
        sb_printf(out, "last_tool: %s\nlast_action_utc: %s\n",
                  g_input.last_tool, g_input.last_action_utc);
    else
        sb_puts(out, "last_tool: none\n");
    sb_printf(out, "actions: %lu\n", g_input.action_count);
#ifdef _WIN32
    sb_puts(out, "local_input_detection: available "
                 "(GetLastInputInfo)\n");
#else
    sb_puts(out, "local_input_detection: unavailable on this "
                 "machine (no Windows desktop)\n");
#endif
    sb_printf(out, "kill_switch: %s\n",
              tether_kill_switch_engaged(cfg) ? "engaged" : "clear");
    return 0;
}

/* ---------------- registration + dispatch ------------------- */

int tether_input_tool_call(TetherConfig *cfg, const char *origin,
                           const char *name, const Json *args,
                           StrBuf *out,
                           char *summary, size_t summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;
    if (strcmp(name, "mouse_move") == 0)
        return tool_mouse_move(cfg, origin, args, out, summary,
                               summary_len);
    if (strcmp(name, "mouse_click") == 0)
        return tool_mouse_click(cfg, origin, args, out, summary,
                                summary_len);
    if (strcmp(name, "mouse_scroll") == 0)
        return tool_mouse_scroll(cfg, origin, args, out, summary,
                                 summary_len);
    if (strcmp(name, "key_press") == 0)
        return tool_key_press(cfg, origin, args, out, summary,
                              summary_len);
    if (strcmp(name, "type_text") == 0)
        return tool_type_text(cfg, origin, args, out, summary,
                              summary_len);
    if (strcmp(name, "input_status") == 0)
        return tool_input_status(cfg, out, summary, summary_len);
    return -1;
}
