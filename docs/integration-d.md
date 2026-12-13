# Integration notes: Area D (Panels)

Crew D's branch adds exactly two source files: `app/panels.c` and
`app/panels.h`. Everything below is what the coordinator needs to
wire them into the window. No other file on this branch is touched.

## One open question for the coordinator (flagged, not decided here)

BUILD-OUT.md section 9's rail list is Chat, Files, Journal,
Activity, Settings, but Area D's deliverables also include the
Sessions list, and the panel model paragraph names only D's three
views for `panels_*`. The module therefore exposes **four** view
ids and takes no position in code:

```c
PANELS_VIEW_SESSIONS, PANELS_VIEW_FILES,
PANELS_VIEW_JOURNAL, PANELS_VIEW_ACTIVITY
```

Recommended wiring: a sixth rail entry, **Sessions**, between Chat
and Files (shortcuts become Ctrl+1..6). If the rail must stay at
five entries, the fallback is to open the Sessions view from a
"Sessions" button in the Chat view and return to Chat on Load; the
module works unchanged either way. JD/coordinator call.

## Build-file additions (coordinator's pen: CMakeLists.txt, build.bat)

- Add `app/panels.c` to the `muse-tether-app` source list in
  CMakeLists.txt, beside `app/config.c`.
- Add `app/panels.c` to the app compile line in build.bat, same
  place.
- Link dependencies: none new. panels.c uses only draw.h,
  app/config.h (`mt_config_get`), app/session.h (Area A,
  `mt_session_list`), and the server core's `tether_data_dir`
  (server/core.h), which the app already links for config.c.
- **Ordering note:** panels.c cannot compile until Area A's
  `app/session.h` is on the tree. It codes against the section 5
  API exactly as written in BUILD-OUT.md (types and signatures
  unchanged). Bench proof on this branch used a throwaway stub of
  that header in /tmp, copied verbatim from section 5; the stub is
  deliberately not committed.

## Lifecycle calls (app/main.c)

```c
/* once, after the window and draw context exist (end of WM_CREATE
 * is fine; panels_init touches no window state): */
panels_init();

/* in WM_DESTROY, before mt_draw_destroy: */
panels_shutdown();
```

`panels_init` reads `repo_dir` through config, resolves the data
directory through `tether_data_dir`, and calls `panels_refresh()`.
`panels_refresh()` is also safe to call any time: it re-reads the
session list, rebuilds the repo tree (picking up a `repo_dir`
changed in Settings), and reloads both journals.

## View-switcher contract

Rail entries and what they map to:

| Rail entry | View shown in the content region |
| --- | --- |
| Chat | existing conversation surface (unchanged; input row shown) |
| Sessions | `panels_set_view(PANELS_VIEW_SESSIONS)` |
| Files | `panels_set_view(PANELS_VIEW_FILES)` |
| Journal | `panels_set_view(PANELS_VIEW_JOURNAL)` |
| Activity | `panels_set_view(PANELS_VIEW_ACTIVITY)` |
| Settings | Area F's settings view (not this module) |

On every switch to a panel view, main.c calls:

```c
panels_set_view(view);   /* refreshes when the view changes */
ShowWindow(g_edit, SW_HIDE);  /* the input row belongs to Chat */
refresh();                    /* InvalidateRect */
```

and on switching back to Chat, `ShowWindow(g_edit, SW_SHOW)` and
`layout_edit()` as today. Permission prompts (Area E) are
unaffected: they are Chat cards and a rail badge, not a view.

## Paint region

For panel views, the content region replaces both the message area
and the input row:

```c
float px = RAIL_W + PAD;
float py = TITLE_H + 8.0f;
float pw = W - px - PAD;
float ph = H - py - PAD;
panels_paint(g_draw, px, py, pw, ph);
```

(Chat keeps its current geometry, including `area_bottom =
H - INPUT_H - 4.0f`.) Panels paint only inside the region they are
given, clip their lists with `mt_draw_clip_begin/end`, and record
their click hit table during paint, the same pattern main.c uses
for its window controls.

## Click forwarding (WM_LBUTTONDOWN)

After the window controls, Connect/Update, tool rows, and the rail
view-switcher entries have had first claim on the point, and only
when a panel view is active:

```c
PanelsAction act;
if (panels_click((float)pt.x, (float)pt.y, &act)) {
    if (act.kind == PANELS_ACTION_NEW_SESSION) {
        char id[64];
        if (mt_session_create(id, sizeof id)) {
            mt_config_set("active_session", id);
            /* switch to Chat; Area A's conversation layer starts
             * the new session from active_session */
        }
    } else if (act.kind == PANELS_ACTION_LOAD_SESSION) {
        mt_config_set("active_session", act.session_id);
        /* Area A: mt_session_load(act.session_id, ...) into the
         * message list, then switch to Chat */
    }
    refresh();
    return 0;
}
```

The module itself handles selection, directory expand/collapse,
and opening a file in the Files viewer, and reports only the two
session actions outward, because creating/loading a *live*
conversation belongs to Area A and the window, not to the list UI
(section 5: Area A owns the store, Area D owns the list UI).

## Key and wheel forwarding

When a panel view is active, main.c translates WM_KEYDOWN into the
module's platform-neutral key codes and forwards:

```c
VK_UP -> PANELS_KEY_UP        VK_DOWN -> PANELS_KEY_DOWN
VK_PRIOR -> PANELS_KEY_PAGE_UP   VK_NEXT -> PANELS_KEY_PAGE_DOWN
VK_HOME -> PANELS_KEY_HOME    VK_END -> PANELS_KEY_END
VK_RETURN -> PANELS_KEY_ENTER F5 (or Ctrl+R) -> PANELS_KEY_REFRESH
```

```c
PanelsAction act;
if (panels_key(code, &act)) { /* handle act as for clicks */ refresh(); return 0; }
```

Enter on a selected session row reports PANELS_ACTION_LOAD_SESSION,
exactly like clicking it. WM_MOUSEWHEEL over a panel view forwards
as `panels_wheel(delta / WHEEL_DELTA)` followed by a repaint.
Ctrl+1..6 view switching stays main.c's (section 11, with Area F).

## What each view does (as landed)

- **Sessions:** newest first, in exactly the order
  `mt_session_list` returns (title, updated, turns per row). "New
  session" button top-right and per-row click-to-load, both
  reported through PanelsAction as above. Empty state says where
  session files live.
- **Files:** tree over `repo_dir` (directories first, name order,
  `[+]/[-]` expand/collapse, `.git` skipped, depth cap 6, 1024
  entries cap). Clicking a text file opens it read-only in the
  right-hand viewer: bounded read of at most 256 KiB; a larger file
  is reported by size and not loaded; a file with a NUL in its
  bytes is reported as binary and not shown. No repo_dir, or a
  repo_dir that does not exist, is stated plainly in the panel.
  Nothing in this panel edits, moves, or deletes files.
- **Journal:** `tether.journal` and `app.journal` from the data
  directory, merged and sorted by their ISO timestamps, **newest
  last**, opening scrolled to the newest entry ("follow" mode;
  scrolling up releases it, End restores it). Lines that do not
  parse as timestamped records are shown whole, never dropped.
- **Activity:** the same loaded journals, filtered to
  tether.journal tool-call lines (the `server` lifecycle lines stay
  journal-only), each presented as
  `ts  tool  args  ->  result`, with a `REFUSED` marker and red
  text when the result/args say "refused", carry a PENDING marker,
  or the result starts with "error". The rule is plain substring
  matching, documented in panels.h, not inference.

## Draw-layer requests (Area C's pen; none are blockers)

Panels were built with the existing primitives only. Two small
additions would improve the Files viewer when Area C next opens
draw.h; panels.c does not depend on either:

1. A no-wrap single-line text draw (or a flags parameter on
   `mt_draw_text`). Viewer lines are currently drawn in a 15 px box
   at a 16 px line step; a line longer than the viewer width wraps
   inside its box and its overflow is clipped rather than cleanly
   truncated with an ellipsis.
2. `float mt_measure_text_width(MtDraw*, const char*, float,
   int)` so panels can right-align and center text by measurement
   instead of estimates (the Sessions "New session" label and the
   journal timestamps would use it).

## Verification on this branch

- `gcc -std=c17 -Wall -Wextra` on app/panels.c: clean.
- MinGW cross-compile
  (`x86_64-w64-mingw32-gcc-win32 -std=c17 -Wall -Wextra -c`):
  clean.
- Native unit test of the separable logic (journal line parsing,
  activity/refusal classification, binary detection, bounded file
  read, journal file loading): **31 checks, 0 failures**. The test
  source lives outside the repo (tests/ is the coordinator's pen);
  if the coordinator wants it landed, it drops in as
  `tests/test_panels.c` unchanged apart from its stub block, which
  integration replaces with the real session/config/draw linkage.
- Windows runtime, the MSVC build through build.bat, and the
  125/150 percent DPI pass over these views are **not** claimed;
  they await JD's workstation (BUILD-OUT.md section 13).
