# Integration Phase 4: App surfaces (UI mimicry wave 1)

Branch `phase4/app-surfaces`, branched from `main` at 12adee8
(verified by ls-remote at campaign start; Phase 3 lands in
parallel and integrates against this branch's main.c, which was
kept minimal and additive: no restructuring, no moved blocks).
Charter: feature map Part 2 rows U-13, U-15, U-16 and feature
rows F-38, F-43, F-44. Clean-room throughout: OpenBot's look and
behavior are the reference; no code, asset, or text was copied.
The tray icon is drawn at runtime with GDI; all words are ours.

## What landed, per ID

### F-38 / U-16: Theme palette files with live reload (ADAPT) — landed, bench-verified

- New `app/palette_file.h/.c`. The compiled-in palette
  (`app/palette.h`) stays the default and the fallback.
- Palette file format (ours): plain text, one
  `name = #RRGGBB` or `name = R,G,B` per line, `#` comments.
  Names: canvas, rail, surface, surface_user, surface_raised,
  field, hover, border, border_focus, text, text_dim,
  text_faint, accent, accent_hover, on_accent, ok, warn, bad,
  close_hover, white. Partial files are allowed: a name the file
  does not mention keeps its current value, so a file can
  override just the accent.
- Refusal rule: an unknown name, a bad value, a line without
  `=`, or an empty file refuses the whole file with a
  plain-language reason; the previous palette stays in use.
  A missing file is not an error: the built-in palette stands.
- Appearance: Dark / Light / System buttons in Settings
  (Appearance section). Light is a built-in light palette with
  our own values. System follows the per-user
  `AppsUseLightTheme` registry value, read when the palette is
  (re)loaded; the Settings line says honestly that System is
  picked up at startup and on Reload, not continuously.
- Live reload, stated honestly: there is no filesystem watcher.
  The window polls the palette file's mtime/size on a 2-second
  timer (`mt_palette_maybe_reload`) and the Settings Appearance
  section has a Reload palette file button running the same
  path. A file that turns invalid mid-edit keeps the previous
  palette and notes the reason in Settings (never spammed into
  Chat). One accumulation caveat: a reload applies the file
  over the current palette, so deleting a line from the file
  does not revert that one color until the next start, where
  the base palette is built fresh.
- Wiring in main.c: the `COL_*` aliases are now filled by
  `apply_palette()` from the active `MtPalette`; all existing
  paint code is untouched. The Settings view itself still paints
  with the compiled-in `MT_PAL_*` colors (palette.h), so the
  Settings surface does not yet follow the file/light palette;
  the main window (rail, cards, chrome) does.

### F-43: Customizable keyboard shortcuts (ADAPT) — landed, bench-verified

- New `app/keys.h/.c`. Nine actions: Send, Push-to-talk, the six
  view switches (Chat..Settings), Stop/cancel. The shipped table
  (Ctrl+Enter, Ctrl+Alt+Space, Ctrl+1..6, Esc) is the default
  and the fallback; an invalid stored chord falls back to that
  action's default, never to a half-parsed chord.
- Settings gains a Keyboard Shortcuts section (this is also the
  F-44 surface extension for this feature): each row shows the
  live binding; clicking a row arms capture, the next key press
  (with modifiers, read by the window) becomes the binding;
  Esc cancels the capture, Delete sets the action to Off.
  A Reset to defaults button restores the shipped table.
- Conflict detection, enforced in `mt_keys_set` so every editor
  inherits it: a chord another enabled action already holds is
  refused with a plain message naming that action, and nothing
  is changed or stolen; Alt+F4 (the window's own close chord)
  is refused the same way. A refused capture stays armed so
  another chord can be tried at once.
- Dispatch: the window resolves chords through the loaded
  bindings (`chord_action` over `mt_keys_find`). View keys and
  push-to-talk dispatch exactly by binding. Send also fires from
  its binding in the edit control (plain Enter still sends too:
  that is the edit box's standing behavior, kept). A rebound
  Stop chord (anything but Esc) cancels an armed shell command
  or stops the agent; the shipped Esc keeps its existing richer
  cancel chain in the edit control (permission confirmations
  included), unchanged.

### U-15: Account popover with update controls (ADAPT, Tether form) — landed, bench-verified (model); window wiring bench-compiled

- New `app/account.h/.c`. The Tether has no account (F-37/F-44
  declined one), so the popover carries what is true here: the
  connection state and the server name/version as reported,
  the configured agent command ("Agent on this end"), the
  server permission mode as displayed in the rail, and the
  update state with Check for updates / Update now buttons.
  Before any check the update line says plainly that no check
  has run yet in this session; nothing is invented.
- Home: clicking the rail's MUSE header toggles the popover,
  drawn as an overlay card at the content area's top-left.
  Any click closes it; the buttons run the window's existing
  two-step update path (`on_update_click` over
  `app/update.h`: side-effect-free check, apply only after a
  check reported behind). No second updater was grown.
  The window tracks the update state from the real
  `WM_TETHER_UPDATE_DONE` outcomes (up-to-date / behind /
  failed / applying).

### U-13: Menu-bar / system-tray presence (ADAPT) — landed (model bench-verified; Win32 plumbing workstation-only)

- New `app/tray.h/.c`. The menu model and tooltip are pure and
  bench-tested: a disabled connection-state label (the same
  honest state the rail shows), Show/Hide window, Quit.
  Left-click on the icon toggles the window; right-click opens
  the menu; menu commands arrive as WM_COMMAND with the model
  ids. The tooltip follows the connection state through
  `mt_tray_set_state` (called from the same sync that fills
  the popover).
- The Shell_NotifyIcon plumbing and the icon are Windows-only.
  The icon is generated at runtime with GDI (an accent disc
  with a white link glyph drawn from strokes and dots) from
  our own drawing code; no asset file exists or was copied.
- Scope note against the map row: the map also mentions the
  screen-question action and the F-01 input-control indicator
  on the tray. Those belong to F-01's crew and are not in this
  charter's scoped menu (show/hide, connection state, quit);
  the menu model takes its items from a state struct, so
  adding them later is additive.

### F-44: Settings surfaces (ADAPT) — extended, as chartered by the two features above

- Settings gains the Appearance section (F-38), a Palette file
  text field, and the Keyboard Shortcuts section (F-43). No
  billing section exists or was drawn (declined with F-31/F-37).

### F-09 / F-10 app-side support (added at the server-hands crew's request, U-10) — landed, bench-verified

- `app/perms.c`'s known-class list now includes the Phase 4
  gate subjects landed by the server-hands crew, so their
  permission cards render under their own names instead of
  falling back to the shell_exec label: `list_windows`,
  `list_processes`, `process_start <path>`,
  `process_focus <pid>`, `process_stop <pid>`,
  `clipboard_read`, `clipboard_write (<n> bytes)`.
  Display correctness only: class derivation (whole first
  token, never a prefix — `process_startx` still falls through
  to shell_exec) and the prompt text. Each new class gets its
  own plain prompt line in the capture_screen/write_file
  pattern; clipboard_write states the byte count recorded in
  its subject when it has the recorded shape. Server-side
  gating is untouched and unaffected.

## Config keys added (all through app/config.h, tether-app.conf)

- `appearance` — `dark` | `light` | `system` (F-38).
- `palette_file` — path of the palette file; empty/absent =
  built-in palette (F-38). Also editable as the Settings
  "Palette file" field.
- `shortcut_send`, `shortcut_talk`, `shortcut_view_chat`,
  `shortcut_view_sessions`, `shortcut_view_files`,
  `shortcut_view_journal`, `shortcut_view_activity`,
  `shortcut_view_settings`, `shortcut_stop` — chord text
  (`Ctrl+Enter`, `Off`, ...) (F-43).

`app/settings.c`'s model also round-trips `appearance` and
`palette_file` through its save/load with the other fields.

## Build wiring

`app/palette_file.c`, `app/keys.c`, `app/account.c`,
`app/tray.c` added to build.bat, CMakeLists.txt, and the
build-check app cross-compile line; `-ladvapi32` /
advapi32.lib added for the registry read. `tests/build-check.sh`
also gained the surfaces test line and the settings test now
links palette_file.c + keys.c.

## Bench results

- `tests/test_surfaces.c` (new): 106 checks, 0 failures —
  palette parse/load/watch-reload (including broken-edit
  refusal), appearance, config round-trips, key parse/format/
  conflict/reserved/Off/reset, Settings capture flow,
  popover click rules, tray menu model.
- `tests/test_perms.c`: 158 checks, 0 failures (was 139;
  +19 for the F-09/F-10 classes, their prompt lines, and the
  near-miss prefix fall-throughs).
- `tests/test_settings.c`: 103 checks, 0 failures (unchanged).
- `tests/build-check.sh`: all passed, including the app
  cross-compile for Windows (MinGW win32 flavor) with no
  warnings from the new or edited files.

## Workstation list (DPI / runtime, awaiting JD's machine)

1. Tray: icon appears, tooltip follows Connect/Disconnect,
   left-click show/hide, right-click menu labels and Quit, at
   100/125/150 percent DPI; the runtime-drawn icon's legibility
   at the small tray size.
2. Popover: MUSE-header toggle, overlay placement and text
   wrap at the three DPIs; Check/Update now flows against a
   real checkout (behind and up-to-date).
3. Appearance: Dark/Light/System switching live from Settings;
   System against both Windows themes; palette file beside the
   app edited while running (timer reload within ~2 s) and a
   deliberately broken edit (previous palette kept, Settings
   note readable). The Settings view's own colors staying on
   the compiled-in palette is known and stated above.
4. Keyboard: capture flow with real modifier keys (including
   Ctrl+Alt+Space rebind and a deliberate conflict), Reset,
   and dispatch of rebound view keys from both the window and
   the edit control.
5. Permission cards for the F-09/F-10 subjects against a real
   server-hands build: cards naming list_windows /
   process_stop / clipboard_write with the byte count.
6. MSVC build through build.bat (the bench proves MinGW only).
