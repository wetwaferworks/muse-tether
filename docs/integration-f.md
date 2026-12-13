# Integration F: Settings, first run, polish (Area F)

Branch `buildout/f`. Files added: `app/settings.c`, `app/settings.h`,
`app/palette.h`, this file. Nothing else was touched. Normative
source: `docs/BUILD-OUT.md` section 11; plan sections 13 and 14.

## Build-file additions (coordinator's pen)

- Add `app/settings.c` to the app source list in `build.bat`,
  `CMakeLists.txt`, and the app cross-compile line of
  `tests/build-check.sh` (it links beside `app/config.c`; it uses
  `tether_data_dir` from `server/core.c`, already linked, and on
  Windows `ShellExecuteW`, so add `-lshell32` to the app link line).
- Optional but recommended: add `tests/test_settings.c` (Area F's
  native test; the bench copy was run from outside the tree because
  the tests directory is not Area F's pen) to the build check. It
  links `app/settings.c app/config.c server/core.c` plus draw-layer
  stubs it carries itself, sets `MUSE_TETHER_HOME` to a temp dir,
  and exercises the config round-trip through a real
  `tether-app.conf`. Bench result at handoff: 78 checks, 0 failures.

## Palette adoption

`app/palette.h` defines the palette as `MT_PAL_*` macros expanding
to `MtColor` compound literals (no storage, no unused warnings).
At integration (F is last, section 12), replace main.c's local
`COL_*` definitions with the `MT_PAL_*` equivalents:

| main.c today | palette.h |
| --- | --- |
| COL_CANVAS | MT_PAL_CANVAS |
| COL_RAIL | MT_PAL_RAIL |
| COL_CARD | MT_PAL_SURFACE |
| COL_CARD_USER | MT_PAL_SURFACE_USER |
| COL_BORDER | MT_PAL_BORDER |
| COL_TEXT | MT_PAL_TEXT |
| COL_DIM | MT_PAL_TEXT_DIM |
| COL_ACCENT | MT_PAL_ACCENT |
| COL_ACCENT_HOVER | MT_PAL_ACCENT_HOVER |
| COL_BTN_HOVER | MT_PAL_HOVER |
| COL_CLOSE_HOVER | MT_PAL_CLOSE_HOVER |
| COL_WHITE | MT_PAL_WHITE |

New names with no main.c counterpart yet: `MT_PAL_SURFACE_RAISED`,
`MT_PAL_FIELD`, `MT_PAL_BORDER_FOCUS` (same value as the accent),
`MT_PAL_TEXT_FAINT`, `MT_PAL_ON_ACCENT`, `MT_PAL_OK`, `MT_PAL_WARN`,
`MT_PAL_BAD`. Two values differ slightly from Phase 1 by design of
the refinement: rail `MT_PAL_RAIL` is (19,25,34) vs the old
(21,28,38). Everything else matches the existing window exactly.

## Settings view wiring (main.c)

State: one `MtSettingsView g_settings_view;` plus a current-view
variable using the `MT_VIEW_*` indices from settings.h (Chat 0,
Files 1, Journal 2, Activity 3, Settings 4).

1. At startup (WM_CREATE): `mt_settings_view_init(&g_settings_view);`
   then run the first-run probe (below) and
   `mt_settings_view_set_checks(...)`.
2. Paint: when the current view is `MT_VIEW_SETTINGS`, hide the
   EDIT box and call, inside the content region
   (x = RAIL_W + PAD, y = TITLE_H + 8, w = window width - x - PAD):
   `float need = mt_settings_paint(g_draw, &g_settings_view, x, y, w, h);`
   The view stores its own hit regions during paint, exactly like
   main.c's existing rect discipline. If `need` exceeds the region
   height, the coordinator scrolls by re-painting at `y - scroll`
   under the content clip (the view itself is scroll-agnostic).
3. Clicks: in WM_LBUTTONDOWN, when the current view is Settings,
   route the point to `mt_settings_click(&g_settings_view, px, py)`
   before the existing rail/tool handling. Handle the result:
   - `MT_SETTINGS_CLICK_PERMISSIONS`: switch to Area E's permission
     surface (or show its card). Area F never writes tether.conf.
   - `MT_SETTINGS_CLICK_SAVED` / `SAVE_FAILED` / `SIGNIN` /
     `SIGNIN_FAILED`: just `refresh()`; the view's status line
     already says what happened, in plain words.
   - `MT_SETTINGS_CLICK_FIELD`: set keyboard focus handling to the
     settings fields (see keys) and `refresh()`.
   Also track hover in WM_MOUSEMOVE the same way: set
   `hover_save` / `hover_signin` / `hover_perm` on the view from the
   stored button regions and refresh on change.
4. Keys: while the Settings view is current, feed the window's key
   handling (a WH_KEYBOARD hook is not needed; do it in the EDIT
   subclass replacement for this view, or a `WM_KEYDOWN` /
   `WM_CHAR` branch in wnd_proc when Settings is current):
   - printable chars and Backspace/Delete: `mt_settings_char(&view, codepoint)`
     (codepoint 8 = backspace, 127 = delete).
   - Tab / Shift+Tab: `mt_settings_key(&view, MT_SETTINGS_KEY_TAB / MT_SETTINGS_KEY_SHIFT_TAB)`.
   - Enter in a field: `mt_settings_key(&view, MT_SETTINGS_KEY_ENTER)`
     (saves, same as the Save button).
   - Esc: `mt_settings_key(&view, MT_SETTINGS_KEY_ESCAPE)` blurs;
     if no field is focused, Esc keeps its section 11 meaning
     (stop/cancel) and belongs to the global shortcut handling.

## First-run checklist on Chat

At startup and after every Settings save:

```c
MtSettings s; mt_settings_load(&s);
char repo_buf[1024], agent_buf[512];
MtFirstRunProbes probes;
mt_first_run_probe(&probes, app_dir_utf8, &s, NULL,
                   repo_buf, sizeof repo_buf, agent_buf, sizeof agent_buf);
MtCheckResult results[MT_CHECK_COUNT];
int n = mt_first_run_run(&probes, results, MT_CHECK_COUNT);
mt_settings_view_set_checks(&g_settings_view, results, n);
g_show_checklist = !mt_first_run_blocking_pass(results, n);
```

`app_dir_utf8` is the directory containing the running exe
(GetModuleFileNameW, converted to UTF-8, directory part only).
The third probe argument after `&s` is the Eagle Ear model dir;
pass NULL to use `<app dir>/eagle-ear-model`, or pass Area B's
resolved model dir when voice integration lands.

On Chat, while `g_show_checklist` is true, paint the card at the
top of the message area before the message cards:

```c
float used = mt_settings_paint_checklist_card(
    g_draw, results, n, area_x, area_top, area_w);
```

and offset the message list by `used + CARD_GAP`. The card hides
itself by the flag as soon as every blocking check passes; the
Eagle Ear check is non-blocking and never holds the card open.
The same results live permanently in Settings (painted by
`mt_settings_paint` from the view state).

## Sign in button placement

The Settings view already carries the Sign in button beside Save,
with `MT_SIGNIN_TEXT` under it (browser sign-in, app never handles
credentials, nothing returns yet). If the coordinator also wants a
rail entry: a rail button whose click calls `mt_signin_open()`
directly and posts a Tether card quoting `MT_SIGNIN_TEXT`. No
other wiring exists or is needed; there is deliberately no token,
cookie, or password path (plan section 14 ruling).

## Shortcuts (global, coordinator wires once)

Read the table, do not copy it: `mt_shortcuts()` /
`mt_shortcuts_count()` in settings.h. In wnd_proc / edit_proc:

- Ctrl+Enter: send (extend `edit_proc`: VK_RETURN with Ctrl held
  calls the existing `edit_send()`; plain Enter keeps today's
  behavior).
- Ctrl+Alt+Space: call Area B's `voice_start_dictation()` /
  `voice_stop_dictation()` toggle (absent until B integrates; the
  Settings list already documents it).
- Ctrl+1..5: set the current view; resolve the digit through
  `mt_shortcut_for_view_key(digit)->view`.
- Esc: existing behavior (cancel armed shell command) plus Area A's
  stop for an in-flight agent run.

The Settings view renders this same table, so the list the user
reads and the list the window obeys cannot drift.

## What awaits the workstation

Windows runtime of the Settings view (paint/click/key at 100/125/
150 percent DPI), ShellExecuteW opening the browser, the Tailscale
service probe path (the bench exercised only the pure logic and
the PATH fallback), and the MSVC build through build.bat.
