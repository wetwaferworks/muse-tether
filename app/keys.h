/* keys.h - Phase 4 F-43: rebindable keyboard shortcuts.
 *
 * The shipped shortcut table (app/settings.h's mt_shortcuts()) is
 * the default and the fallback. Bindings are chords: modifiers
 * (Ctrl / Alt / Shift) plus one key, or disabled ("Off"). They
 * persist through app/config.h, one key per action:
 *   shortcut_send, shortcut_talk, shortcut_view_chat,
 *   shortcut_view_sessions, shortcut_view_files,
 *   shortcut_view_journal, shortcut_view_activity,
 *   shortcut_view_settings, shortcut_view_browser,
 *   shortcut_view_tasks, shortcut_stop
 * Values are chord text ("Ctrl+Enter", "Ctrl+1", "Esc", "Off").
 *
 * Conflict rule, enforced here so every editor surface inherits
 * it: setting a chord another enabled action already holds is
 * refused with a plain message naming that action; the existing
 * binding is never silently stolen or cleared. Reserved chords
 * the window itself owns (Alt+F4, the OS close chord) are refused
 * the same way. Reset restores the shipped table in one call.
 *
 * Key codes are Win32 virtual-key codes, carried as plain ints so
 * this module and its tests stay platform-neutral.
 */
#ifndef MUSE_TETHER_KEYS_H
#define MUSE_TETHER_KEYS_H

#include <stddef.h>
/* Self-contained: key codes are plain ints (Win32 vk values). */

enum {
    MT_KEYACT_SEND = 0,
    MT_KEYACT_TALK,
    MT_KEYACT_VIEW_CHAT,
    MT_KEYACT_VIEW_SESSIONS,
    MT_KEYACT_VIEW_FILES,
    MT_KEYACT_VIEW_JOURNAL,
    MT_KEYACT_VIEW_ACTIVITY,
    MT_KEYACT_VIEW_SETTINGS,
    MT_KEYACT_VIEW_BROWSER,
    MT_KEYACT_VIEW_TASKS,
    MT_KEYACT_STOP,
    MT_KEYACT_COUNT
};

typedef struct {
    int ctrl, alt, shift;
    int vk;       /* virtual-key code; 0 = disabled ("Off") */
} MtBinding;

typedef struct {
    MtBinding b[MT_KEYACT_COUNT];
} MtKeyBindings;

/* Display name and default chord text per action. */
const char *mt_keyact_name(int action);
const char *mt_keyact_default_spec(int action);
/* The view a view-action targets, or -1. */
int mt_keyact_view(int action);

/* Chord text <-> binding. Parse accepts "Ctrl+Alt+Space", "ctrl+1",
 * "Esc"/"Escape", "F5", letters, digits, "Off"/"" (disabled).
 * Returns 1 on success. Format writes the canonical text. */
int mt_keys_parse(const char *spec, MtBinding *out);
void mt_keys_format(const MtBinding *b, char *out, size_t out_len);
int mt_keys_equal(const MtBinding *a, const MtBinding *b);
/* A display name for a bare virtual-key code ("Enter", "Space",
 * "1", "A", "F5"); used when capturing a pressed key. */
void mt_keys_vk_name(int vk, char *out, size_t out_len);
/* Build a chord spec from modifiers + vk (capture helper). */
void mt_keys_spec_from_chord(int ctrl, int alt, int shift, int vk,
                             char *out, size_t out_len);

void mt_keys_defaults(MtKeyBindings *out);
/* Load from config over the defaults (an unreadable or invalid
 * stored chord falls back to that action's default). */
void mt_keys_load(MtKeyBindings *out);
/* Save every binding through config. Returns 1 when all wrote. */
int mt_keys_save(const MtKeyBindings *kb);
/* Reset = defaults + save. */
int mt_keys_reset(MtKeyBindings *kb);

/* Set one action's chord from spec text. Returns 1 on success;
 * 0 with err filled (plain words) when the spec is invalid, the
 * chord is reserved, or another enabled action already holds it.
 * On refusal *kb is unchanged. Setting "Off" always succeeds. */
int mt_keys_set(MtKeyBindings *kb, int action, const char *spec,
                char *err, size_t err_len);

/* The action a live chord triggers, or -1. Disabled bindings
 * never match; a bare key with no modifiers only matches a
 * binding recorded with no modifiers. */
int mt_keys_find(const MtKeyBindings *kb, int ctrl, int alt,
                 int shift, int vk);

#endif
