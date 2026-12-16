/* keys.c - see keys.h. Platform-neutral; vk codes are numbers. */
#include "keys.h"
#include "config.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Win32 virtual-key codes used here (stable public values). */
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_F1 0x70
#define VK_F4 0x73

static const char *k_names[MT_KEYACT_COUNT] = {
    "Send the message", "Dictation toggle",
    "Switch to the Chat view", "Switch to the Sessions view",
    "Switch to the Files view", "Switch to the Journal view",
    "Switch to the Activity view", "Switch to the Settings view",
    "Switch to the Browser view", "Switch to the Tasks view",
    "Stop / cancel",
};
static const char *k_defaults[MT_KEYACT_COUNT] = {
    "Ctrl+Enter", "Ctrl+Alt+Space",
    "Ctrl+1", "Ctrl+2", "Ctrl+3", "Ctrl+4", "Ctrl+5", "Ctrl+6",
    "Ctrl+7", "Ctrl+8",
    "Esc",
};
static const char *k_config_keys[MT_KEYACT_COUNT] = {
    "shortcut_send", "shortcut_talk",
    "shortcut_view_chat", "shortcut_view_sessions",
    "shortcut_view_files", "shortcut_view_journal",
    "shortcut_view_activity", "shortcut_view_settings",
    "shortcut_view_browser", "shortcut_view_tasks",
    "shortcut_stop",
};

const char *mt_keyact_name(int a) {
    return (a >= 0 && a < MT_KEYACT_COUNT) ? k_names[a] : "";
}
const char *mt_keyact_default_spec(int a) {
    return (a >= 0 && a < MT_KEYACT_COUNT) ? k_defaults[a] : "";
}
int mt_keyact_view(int a) {
    if (a >= MT_KEYACT_VIEW_CHAT && a <= MT_KEYACT_VIEW_TASKS)
        return a - MT_KEYACT_VIEW_CHAT;
    return -1;
}

void mt_keys_vk_name(int vk, char *out, size_t n) {
    if (!out || !n) return;
    switch (vk) {
        case VK_RETURN: snprintf(out, n, "Enter"); return;
        case VK_ESCAPE: snprintf(out, n, "Esc"); return;
        case VK_SPACE: snprintf(out, n, "Space"); return;
        case VK_TAB: snprintf(out, n, "Tab"); return;
        case VK_BACK: snprintf(out, n, "Backspace"); return;
        case VK_DELETE: snprintf(out, n, "Delete"); return;
        case VK_INSERT: snprintf(out, n, "Insert"); return;
        case VK_HOME: snprintf(out, n, "Home"); return;
        case VK_END: snprintf(out, n, "End"); return;
        case VK_PRIOR: snprintf(out, n, "PageUp"); return;
        case VK_NEXT: snprintf(out, n, "PageDown"); return;
        case VK_LEFT: snprintf(out, n, "Left"); return;
        case VK_UP: snprintf(out, n, "Up"); return;
        case VK_RIGHT: snprintf(out, n, "Right"); return;
        case VK_DOWN: snprintf(out, n, "Down"); return;
        default: break;
    }
    if (vk >= VK_F1 && vk < VK_F1 + 12) {
        snprintf(out, n, "F%d", vk - VK_F1 + 1); return;
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        snprintf(out, n, "%c", vk); return;
    }
    snprintf(out, n, "Key%d", vk);
}

static int key_from_name(const char *s) {
    char up[32];
    size_t i;
    for (i = 0; i + 1 < sizeof up && s[i]; i++)
        up[i] = (char)toupper((unsigned char)s[i]);
    up[i] = '\0';
    if (!strcmp(up, "ENTER") || !strcmp(up, "RETURN")) return VK_RETURN;
    if (!strcmp(up, "ESC") || !strcmp(up, "ESCAPE")) return VK_ESCAPE;
    if (!strcmp(up, "SPACE") || !strcmp(up, "SPACEBAR")) return VK_SPACE;
    if (!strcmp(up, "TAB")) return VK_TAB;
    if (!strcmp(up, "BACKSPACE") || !strcmp(up, "BACK")) return VK_BACK;
    if (!strcmp(up, "DELETE") || !strcmp(up, "DEL")) return VK_DELETE;
    if (!strcmp(up, "INSERT") || !strcmp(up, "INS")) return VK_INSERT;
    if (!strcmp(up, "HOME")) return VK_HOME;
    if (!strcmp(up, "END")) return VK_END;
    if (!strcmp(up, "PAGEUP") || !strcmp(up, "PGUP")) return VK_PRIOR;
    if (!strcmp(up, "PAGEDOWN") || !strcmp(up, "PGDN")) return VK_NEXT;
    if (!strcmp(up, "LEFT")) return VK_LEFT;
    if (!strcmp(up, "UP")) return VK_UP;
    if (!strcmp(up, "RIGHT")) return VK_RIGHT;
    if (!strcmp(up, "DOWN")) return VK_DOWN;
    if (up[0] == 'F' && up[1]) {
        int f = atoi(up + 1);
        if (f >= 1 && f <= 12 && up[1 + (f >= 10 ? 2 : 1)] == '\0')
            return VK_F1 + f - 1;
    }
    if (up[0] && !up[1] && (isdigit((unsigned char)up[0]) ||
                            isalpha((unsigned char)up[0])))
        return up[0];
    return -1;
}

int mt_keys_parse(const char *spec, MtBinding *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!spec) return 0;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", spec);
    /* trim */
    char *s = buf;
    while (*s == ' ' || *s == '\t') s++;
    size_t len = strlen(s);
    while (len && (s[len-1] == ' ' || s[len-1] == '\t')) s[--len] = '\0';
    if (!*s) { out->vk = 0; return 1; } /* empty = Off */
    /* case-insensitive Off */
    char low[128];
    for (size_t i = 0; i <= len && i + 1 < sizeof low; i++)
        low[i] = (char)tolower((unsigned char)s[i]);
    if (!strcmp(low, "off") || !strcmp(low, "none")) { out->vk = 0; return 1; }
    int got_key = 0;
    /* Manual '+' split: strtok_r is not C17-portable (hidden under
     * -std=c17 on glibc, absent on MSVC). */
    for (char *tok = s; tok; ) {
        char *plus = strchr(tok, '+');
        if (plus) *plus = '\0';
        char *next = plus ? plus + 1 : NULL;
        while (*tok == ' ') tok++;
        char t[32];
        snprintf(t, sizeof t, "%s", tok);
        size_t tl = strlen(t);
        while (tl && t[tl-1] == ' ') t[--tl] = '\0';
        char tu[32];
        for (size_t i = 0; i <= tl && i + 1 < sizeof tu; i++)
            tu[i] = (char)toupper((unsigned char)t[i]);
        if (!strcmp(tu, "CTRL") || !strcmp(tu, "CONTROL")) out->ctrl = 1;
        else if (!strcmp(tu, "ALT")) out->alt = 1;
        else if (!strcmp(tu, "SHIFT")) out->shift = 1;
        else {
            if (got_key) return 0;
            int vk = key_from_name(t);
            if (vk < 0) return 0;
            out->vk = vk;
            got_key = 1;
        }
        tok = next;
    }
    return got_key;
}

void mt_keys_format(const MtBinding *b, char *out, size_t n) {
    if (!out || !n) return;
    if (!b || !b->vk) { snprintf(out, n, "Off"); return; }
    char key[32];
    mt_keys_vk_name(b->vk, key, sizeof key);
    snprintf(out, n, "%s%s%s%s",
             b->ctrl ? "Ctrl+" : "", b->alt ? "Alt+" : "",
             b->shift ? "Shift+" : "", key);
}

void mt_keys_spec_from_chord(int ctrl, int alt, int shift, int vk,
                             char *out, size_t n) {
    MtBinding b;
    memset(&b, 0, sizeof b);
    b.ctrl = !!ctrl; b.alt = !!alt; b.shift = !!shift; b.vk = vk;
    mt_keys_format(&b, out, n);
}

int mt_keys_equal(const MtBinding *a, const MtBinding *b) {
    if (!a || !b) return 0;
    if (!a->vk && !b->vk) return 1;
    return a->ctrl == b->ctrl && a->alt == b->alt &&
           a->shift == b->shift && a->vk == b->vk;
}

void mt_keys_defaults(MtKeyBindings *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    for (int i = 0; i < MT_KEYACT_COUNT; i++)
        mt_keys_parse(k_defaults[i], &out->b[i]);
}

void mt_keys_load(MtKeyBindings *out) {
    mt_keys_defaults(out);
    if (!out) return;
    for (int i = 0; i < MT_KEYACT_COUNT; i++) {
        char buf[128];
        if (mt_config_get(k_config_keys[i], buf, sizeof buf)) {
            MtBinding b;
            if (mt_keys_parse(buf, &b)) out->b[i] = b;
            /* invalid stored text keeps the default, never a
             * half-parsed chord */
        }
    }
}

int mt_keys_save(const MtKeyBindings *kb) {
    if (!kb) return 0;
    int ok = 1;
    for (int i = 0; i < MT_KEYACT_COUNT; i++) {
        char buf[128];
        mt_keys_format(&kb->b[i], buf, sizeof buf);
        if (!mt_config_set(k_config_keys[i], buf)) ok = 0;
    }
    return ok;
}

int mt_keys_reset(MtKeyBindings *kb) {
    if (!kb) return 0;
    mt_keys_defaults(kb);
    return mt_keys_save(kb);
}

static int is_reserved(const MtBinding *b) {
    /* Alt+F4 is the operating system's close chord for the window;
     * rebinding an app action onto it would fight the window. */
    return b->alt && !b->ctrl && b->vk == VK_F4;
}

int mt_keys_set(MtKeyBindings *kb, int action, const char *spec,
                char *err, size_t err_len) {
    if (err && err_len) err[0] = '\0';
    if (!kb || action < 0 || action >= MT_KEYACT_COUNT) {
        if (err && err_len) snprintf(err, err_len, "That shortcut row does not exist; nothing was changed.");
        return 0;
    }
    MtBinding nb;
    if (!mt_keys_parse(spec, &nb)) {
        if (err && err_len) snprintf(err, err_len,
            "That is not a key combination this app can use (try words like Ctrl+Enter, Ctrl+Alt+Space, or Off); nothing was changed.");
        return 0;
    }
    if (nb.vk && is_reserved(&nb)) {
        if (err && err_len) snprintf(err, err_len,
            "Alt+F4 belongs to the window itself (it closes the app), so it cannot be given to a shortcut; nothing was changed.");
        return 0;
    }
    if (nb.vk) {
        for (int i = 0; i < MT_KEYACT_COUNT; i++) {
            if (i == action || !kb->b[i].vk) continue;
            if (mt_keys_equal(&kb->b[i], &nb)) {
                if (err && err_len) snprintf(err, err_len,
                    "That combination is already used by '%s'. Pick another one, or set that action to Off first; nothing was changed.",
                    k_names[i]);
                return 0;
            }
        }
    }
    kb->b[action] = nb;
    return 1;
}

int mt_keys_find(const MtKeyBindings *kb, int ctrl, int alt, int shift, int vk) {
    if (!kb || !vk) return -1;
    MtBinding want;
    memset(&want, 0, sizeof want);
    want.ctrl = !!ctrl; want.alt = !!alt; want.shift = !!shift; want.vk = vk;
    for (int i = 0; i < MT_KEYACT_COUNT; i++)
        if (kb->b[i].vk && mt_keys_equal(&kb->b[i], &want)) return i;
    return -1;
}
