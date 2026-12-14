# Integration notes: Phase 3 scroll fix (Chat clipping defect)

Defect, reported by JD on the Phase 2 build (main 39fde76),
2026-12-13 ~7:01 PM EST: in the Chat view, card text at the bottom
of the card stack was clipped and there was no scrolling in the
chat window. A Permission card was clipped the same way earlier
that day.

## Confirmed mechanism (from the code, app/main.c paint())

The Chat stack had **no scroll state at all**:

- `paint()` summed the full measured height of every message and
  Permission card into `total`, then anchored the stack to the
  bottom of the message area: `y = area_bottom - total`.
- When `total` exceeded the area, one line clamped the start:
  `if (y < area_top) y = area_top;` — and the stack was drawn
  downward from there, past `area_bottom`, inside a clip rect.
- The newest cards therefore landed below the visible area and
  under the clip, permanently: `WM_MOUSEWHEEL` in `wnd_proc`
  handled views 1..5 only and fell through to `DefWindowProcW`
  for Chat, no key scrolled the stack, and there was no scrollbar.

Card *measurement* was never the problem: `card_height` /
`perm_card_height` already measure full wrapped text height with
`mt_measure_text`, so the true stack height was known; it was
simply never used as a scroll range. The Permission card was
clipped by the same path (Permission cards are the tail of the
same stack), and its buttons additionally kept stale rects from
earlier paints when the card itself was not drawn.

## What was implemented

A shared scroll model in `app/panels.h` / `app/panels.c`
(`PanelsScroll`, `panels_scroll_*`), unit-tested natively in
`tests/test_panels.c`. Offset is pixels above the tail: 0 pins
the newest content to the bottom of the viewport. The model
guarantees:

- scroll range = full measured content height minus viewport,
  at any viewport height (the window has no minimum-size clamp
  and can be dragged small; the draw layer renders at a fixed
  96-DPI target, so at 125%/150% display scaling the DIP geometry
  the model sees is unchanged and the range still covers the
  whole stack);
- `panels_scroll_set_total` shifts the offset by the growth delta
  when the user is scrolled up, so arriving/streaming cards never
  yank the reading position; at offset 0 the view follows the
  tail, as before;
- thumb geometry and its drag inverse for the scrollbar.

Chat (`app/main.c`) consumes it:

- **Wheel:** `WM_MOUSEWHEEL` handled for view 0 in both
  `wnd_proc` and the edit control's subclass proc (the wheel goes
  to the focused window, and in Chat view that is the edit box;
  either path lands on the same state). Fractional steps, 54 px
  per notch, the panels module's established step.
- **Scrollbar:** overlay at the message area's right edge, shown
  only on overflow; thumb drags (mouse capture, grab offset kept),
  track clicks page toward the click, hover/drag highlight.
- **Keyboard:** PageUp/PageDown (a viewport less 40 px overlap)
  and Up/Down (one notch) in both `edit_proc` and `wnd_proc`.
  The edit control is single-line, so the arrows had no caret job
  to steal. Sending a message returns the view to the tail
  (the user's own move); loading a session opens at its tail.
- **Input shell:** untouched, pinned below the message area as
  before; the scrollable region is exactly the old message area.
- Permission cards scrolled out of the area now have their button
  rects cleared (and a partially visible card keeps rects only
  when its button row is inside the area), so clipped buttons can
  never be clicked blind.

## Per-view audit (all six views)

| View | Before this change | After this change |
| --- | --- | --- |
| Chat | No scrolling of any kind; overflow stack clipped unreachable at the bottom (the defect). | Wheel (both focus paths), draggable scrollbar + track paging, PageUp/PageDown + arrow keys; follow-tail only when already at the bottom. |
| Sessions | Wheel and keys scrolled by rows, but the scroll could run past the last full page, leaving a mostly blank list. | Same inputs; paint and wheel now clamp to the last full page. Content was reachable before; the blank overshoot is gone. |
| Files | Tree and viewer each wheel/keyboard scrolled, BUT opening a file captured the wheel for the viewer: a long tree beside an open file could not be wheeled at all (keyboard selection only). Viewer scroll could also overshoot to a one-line last page. | New `panels_wheel_at`: the wheel scrolls the sub-area under the pointer (main.c forwards the point). Tree and viewer both clamp to a full last page. |
| Journal | Pixel scroll by wheel and keys over the fully measured height, follow-newest semantics. No change needed. | Unchanged (its state predates but matches the shared model: follow at bottom, release on scroll up). |
| Activity | Same implementation as Journal (shared painter). | Unchanged, same as Journal. |
| Settings | Wheel scrolling with the clamp taken from the previous frame's content height (the known one-frame lag seam; content reachable once the first paint lands). | Untouched: reachable before, reachable now; the one-frame lag is a pre-existing cosmetic seam, not this defect, and was not in this crew's scope to change. |

Noted, not fixed (outside this defect class): the Files viewer's
long single lines wrap inside their line box and can clip
horizontally — the draw-layer limitation already recorded in
docs/integration-d.md; and no panel view has a draggable
scrollbar (wheel + keys reach everything there; only Chat was
required to gain one).

## Verification

Bench-verified:

- `tests/build-check.sh`: **all passed** — server native +
  cross-compile, all smokes, all native unit tests, and the app
  cross-compiles for Windows warning-clean under
  `-std=c17 -Wall -Wextra`.
- `tests/test_panels.c`: 54 checks, 0 failures (was 31; +23 cover
  the scroll model: max/clamp, wheel direction and clamping,
  follow-vs-stationary growth, shrink, paging, thumb geometry at
  both ends, the drag inverse round-trip, and the fits-in-view
  case).

Workstation-only (JD's eyes, not claimed here): actual
wheel/drag feel, thumb rendering, and appearance at 125%/150%
DPI on the real build; the MSVC `build.bat` build. The scroll
range math is DPI-independent by construction (fixed 96-DPI DIP
layout), but only the workstation run proves the feel.
