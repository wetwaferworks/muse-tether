/* input.h - Muse Tether desktop input control (Phase 4,
 * docs/OPENBOT-FEATURE-MAP.md row F-01).
 *
 * Five discrete, gated tools put the operator's hands on the
 * desktop, one action per call, never a raw input stream:
 *
 *   mouse_move    {x, y}              subject: mouse_move
 *   mouse_click   {button, x?, y?}    subject: mouse_click
 *   mouse_scroll  {delta, x?, y?}     subject: mouse_scroll
 *   key_press     {keys}              subject: key_press <keys>
 *   type_text     {text}              subject: type_text (<n> chars)
 *
 * plus one read-only, ungated status tool in the machine_status
 * shape:
 *
 *   input_status  {}                  the announcement / yield
 *                                     state described below
 *
 * Discipline (F-01 ADAPT ruling):
 * - Gate checked before any platform code in every tool, in the
 *   systools.c shape: build the subject, check the gate, then
 *   act. The kill switch (tether.stop) is honored like every
 *   tool: dispatch refuses the whole connection when it is
 *   engaged, and each tool here re-checks it before acting.
 * - THE JOURNALING RULE, held without exception: typed content
 *   is NEVER journaled. A type_text summary carries the length
 *   of the text and, on Windows, the target window's class and
 *   title where available, never the content. key_press speaks
 *   a chord grammar of named keys only (see input.c), so a
 *   key_press subject names the action and can never spell a
 *   secret; free text belongs to type_text, whose content is
 *   not journaled, period.
 * - Local hands always win: on Windows, a yield check based on
 *   GetLastInputInfo runs after the gate and before every
 *   action. When local input has landed since the last remote
 *   action, the call does not act: the yield latches, and
 *   remote input resumes only when a later, fresh gated call
 *   finds no newer local input. See input.c for the exact
 *   state machine and its honest limits.
 * - The announcement state: while a remote input tool acts, the
 *   acting tool's name is held in a server-visible state that
 *   input_status reports (with the last action's tool and UTC
 *   time, the yield state, and the action count). The app-side
 *   rendering of that state (the persistent indicator of the
 *   map's U-10/U-13 pointer) is the coordinator's follow-up;
 *   docs/integration-phase4-input.md carries the details.
 * - Windows carries the real implementation (SendInput,
 *   SetCursorPos). No third-party driver binary is bundled.
 *   On a machine without a Windows desktop every tool answers
 *   honestly unavailable, after the gate.
 *
 * Wiring: this file deliberately does NOT edit server/tools.c
 * or server/dispatch.c. TETHER_INPUT_TOOLS_JSON and
 * tether_input_tool_call() are the registration surface, in the
 * transfer crew's pattern; docs/integration-phase4-input.md
 * carries the exact wiring snippet the coordinator applies. */
#ifndef MUSE_TETHER_INPUT_H
#define MUSE_TETHER_INPUT_H

#include "core.h"
#include "json.h"

/* The tools/list fragment for the input tools, as a literal so
 * the bench harness (tests/input_harness.c) can serve the exact
 * same text as its TETHER_TOOLS_JSON without a second copy. */
#define TETHER_INPUT_TOOLS_JSON_LITERAL \
    "[" \
    "{\"name\":\"mouse_move\"," \
    "\"description\":\"Move the workstation mouse pointer to absolute screen coordinates (x, y). One discrete, gated action; never a raw input stream. Governed by the permission model (gate subject 'mouse_move'; the coordinates ride the journal summary and nothing more is recorded). Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Local hands win: if the owner has used the local mouse or keyboard since the last remote action, the call yields and does not act.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"x\":{\"type\":\"number\",\"description\":\"Absolute screen X coordinate.\"}," \
    "\"y\":{\"type\":\"number\",\"description\":\"Absolute screen Y coordinate.\"}" \
    "},\"required\":[\"x\",\"y\"]}}," \
    "{\"name\":\"mouse_click\"," \
    "\"description\":\"Click one mouse button (left, right, or middle) at the current pointer position, or at (x, y) when both coordinates are given. One discrete, gated action. Governed by the permission model (gate subject 'mouse_click'). Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Local hands win: local input since the last remote action makes the call yield without acting.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"button\":{\"type\":\"string\",\"description\":\"One of: left, right, middle.\"}," \
    "\"x\":{\"type\":\"number\",\"description\":\"Optional absolute screen X coordinate to move to first.\"}," \
    "\"y\":{\"type\":\"number\",\"description\":\"Optional absolute screen Y coordinate to move to first.\"}" \
    "},\"required\":[\"button\"]}}," \
    "{\"name\":\"mouse_scroll\"," \
    "\"description\":\"Scroll the mouse wheel by delta notches (positive scrolls up, negative down) at the current pointer position, or at (x, y) when both coordinates are given. One discrete, gated action. Governed by the permission model (gate subject 'mouse_scroll'). Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Local hands win: local input since the last remote action makes the call yield without acting.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"delta\":{\"type\":\"number\",\"description\":\"Wheel notches: positive up, negative down, never zero.\"}," \
    "\"x\":{\"type\":\"number\",\"description\":\"Optional absolute screen X coordinate to move to first.\"}," \
    "\"y\":{\"type\":\"number\",\"description\":\"Optional absolute screen Y coordinate to move to first.\"}" \
    "},\"required\":[\"delta\"]}}," \
    "{\"name\":\"key_press\"," \
    "\"description\":\"Press one chord of named keys, e.g. 'ctrl+shift+esc', 'alt+tab', 'enter', 'f5', or a single letter or digit key. The grammar is named keys joined by '+': free text cannot be spelled through this tool (that is type_text's job), so a key_press journal subject names the action and never a secret. Governed by the permission model (gate subject 'key_press <keys>'). Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Local hands win: local input since the last remote action makes the call yield without acting.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"keys\":{\"type\":\"string\",\"description\":\"One chord of named keys joined by '+', e.g. 'ctrl+shift+esc'.\"}" \
    "},\"required\":[\"keys\"]}}," \
    "{\"name\":\"type_text\"," \
    "\"description\":\"Type text into the focused window, one discrete gated call (max 8192 bytes). The typed content is NEVER journaled and never echoed: the journal summary and result carry only the character count and, on Windows, the target window's class and title. Governed by the permission model (gate subject 'type_text (<n> chars)'). Requires a Windows desktop session; on a machine without one it answers plainly that it is unavailable. Local hands win: local input since the last remote action makes the call yield without acting.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
    "\"text\":{\"type\":\"string\",\"description\":\"The text to type into the focused window.\"}" \
    "},\"required\":[\"text\"]}}," \
    "{\"name\":\"input_status\"," \
    "\"description\":\"Report the remote-input announcement and yield state: whether remote input is live and which tool is acting, the last input action and when, the local-hands yield state, and the kill switch state. Read-only, ungated (the machine_status shape). Carries no typed content, ever.\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}" \
    "]"

/* The tools/list fragment for the six input tools: a JSON array
 * (same shape as TETHER_TOOLS_JSON) the coordinator merges into
 * the server's tool list. */
extern const char TETHER_INPUT_TOOLS_JSON[];

/* Registration entry point for the coordinator's wiring.
 * Returns the number of input tools (6). Stateless to call:
 * the announcement/yield state is created lazily by the tools. */
int tether_input_register(void);

/* Run one input tool by name. Same contract as
 * tether_tool_call: 0 success, 1 error, -1 when the name is not
 * an input tool. summary receives the one-line journal summary
 * (subjects, coordinates, counts; never typed content). */
int tether_input_tool_call(TetherConfig *cfg, const char *origin,
                           const char *name, const Json *args,
                           StrBuf *out,
                           char *summary, size_t summary_len);

#endif /* MUSE_TETHER_INPUT_H */
