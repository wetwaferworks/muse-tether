/* palette.h - the Muse Tether refined dark palette.
 *
 * Clean-room: the look was studied from the reference workspace
 * (near-black blue-grey surfaces, one accent, quiet borders); no
 * code or asset was taken from it. These values are Tether's own,
 * tuned to sit beside the Phase 1 window in app/main.c.
 *
 * Every color the Settings / first-run surface uses comes from
 * here. No other Area F file hard-codes a color. The coordinator
 * adopts these constants into app/main.c at integration time
 * (docs/integration-f.md), after which main.c's local COL_* values
 * and these names describe the same palette.
 *
 * Constants are macros expanding to MtColor compound literals so
 * this header carries no storage and no unused-variable warnings
 * in translation units that use only some of them.
 */
#ifndef MUSE_TETHER_PALETTE_H
#define MUSE_TETHER_PALETTE_H

#include "draw.h"

/* Surfaces: near-black blue-grey, deepest first. */
#define MT_PAL_CANVAS       ((MtColor)MT_COLOR(14, 19, 25))
#define MT_PAL_RAIL         ((MtColor)MT_COLOR(19, 25, 34))
#define MT_PAL_SURFACE      ((MtColor)MT_COLOR(24, 33, 48))
#define MT_PAL_SURFACE_USER ((MtColor)MT_COLOR(29, 44, 66))
#define MT_PAL_SURFACE_RAISED ((MtColor)MT_COLOR(32, 43, 59))
#define MT_PAL_FIELD        ((MtColor)MT_COLOR(17, 23, 32))
#define MT_PAL_HOVER        ((MtColor)MT_COLOR(43, 54, 68))

/* Lines and text. */
#define MT_PAL_BORDER       ((MtColor)MT_COLOR(38, 49, 63))
#define MT_PAL_BORDER_FOCUS ((MtColor)MT_COLOR(76, 154, 255))
#define MT_PAL_TEXT         ((MtColor)MT_COLOR(230, 237, 243))
#define MT_PAL_TEXT_DIM     ((MtColor)MT_COLOR(139, 152, 165))
#define MT_PAL_TEXT_FAINT   ((MtColor)MT_COLOR(102, 116, 132))

/* The one accent, and its hover. */
#define MT_PAL_ACCENT       ((MtColor)MT_COLOR(76, 154, 255))
#define MT_PAL_ACCENT_HOVER ((MtColor)MT_COLOR(102, 168, 255))
#define MT_PAL_ON_ACCENT    ((MtColor)MT_COLOR(255, 255, 255))

/* Status: used sparingly, only for check results and warnings. */
#define MT_PAL_OK           ((MtColor)MT_COLOR(87, 171, 90))
#define MT_PAL_WARN         ((MtColor)MT_COLOR(224, 175, 104))
#define MT_PAL_BAD          ((MtColor)MT_COLOR(224, 108, 108))
#define MT_PAL_CLOSE_HOVER  ((MtColor)MT_COLOR(232, 17, 35))
#define MT_PAL_WHITE        ((MtColor)MT_COLOR(255, 255, 255))

#endif /* MUSE_TETHER_PALETTE_H */
