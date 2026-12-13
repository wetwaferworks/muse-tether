# Integration notes: Area E (Permissions UI) for the coordinator

Branch: `buildout/e`. New files: `app/perms.c`, `app/perms.h`,
`tests/test_perms.c`. Nothing else was touched; `app/main.c`, the
build files, and `tests/build-check.sh` are the coordinator's pen
and everything below is written against them as they stand on main
`c45c07f`.

The module is a **model**, in the panel-model sense of BUILD-OUT
section 9: it owns the pending-request list, the grants.txt /
tether.conf / tether.stop file work, and the app.journal entries.
It has no Win32 and no draw code. Main.c renders prompt cards in
Chat, a badge on the rail, and routes clicks back into the model.
All perms calls happen on the UI thread (file I/O is small and
append-mostly; nothing here may be called from the tether reader
or call threads).

## 1. Build-file additions (coordinator)

- `CMakeLists.txt`, `muse-tether-app` sources: add `app/perms.c`.
  No new libraries: perms.c uses only stdio plus `tether_data_dir`,
  `tether_now_utc`, `tether_oneline` from `server/core.c`, which
  the app already links.
- `build.bat`: add `app/perms.c` to the app compile line, same as
  the other app sources.
- `tests/build-check.sh`:
  - add `app/perms.c` to the app cross-compile command;
  - add the native unit test next to the other native tests:
    ```sh
    gcc -std=c17 -Wall -Wextra -O2 -o build/test_perms \
        tests/test_perms.c app/perms.c server/core.c \
        && ./build/test_perms
    ```
    Current bench result: **94 checks, 0 failures** (parser incl.
    a 511-char recorded command, transient sweep, mode writer,
    deny, allow-forever, kill switch). The test is native-only
    (POSIX `mkdtemp`/`setenv`); `app/perms.c` itself cross-compiles
    warning-clean with the bench MinGW (`-c`), verified.

## 2. Startup hook

In `wWinMain` (or `WM_CREATE`, before any Connect):

```c
#include "perms.h"
perms_init();   /* sweeps leftover transient grants, loads state */
perms_poll();   /* surface anything already waiting in the log */
```

`perms_init()` also belongs at the top of the Connect path if the
data directory could have changed; it is cheap and idempotent.

## 3. Polling

- Timer: `#define IDT_PERMS_POLL 1` (main.c uses no timers today).
  `SetTimer(hwnd, IDT_PERMS_POLL, 2000, NULL)` when
  `WM_TETHER_CONNECTED` reports `info->ok`; `KillTimer` on
  disconnect and on `WM_TETHER_GONE`.
- On `WM_TIMER` with that id, and **immediately** in two more
  places, call:
  ```c
  if (perms_poll() > 0) refresh(); /* new prompt cards + badge */
  ```
  The two extra call sites: right after a successful Connect (the
  spec's "and on Connect"), and in `WM_TETHER_RESULT` after a
  `shell_exec` result lands (a refusal writes a fresh log entry;
  polling there surfaces its prompt card at once instead of up to
  2 s later).
- Polling reads the whole requests log each time; entries are
  de-duplicated against the pending list and the persisted
  resolved set (`perms-resolved.txt`), so repeat polls are safe.

## 4. Prompt cards (Chat view)

Permission prompts are cards in Chat, not a view (BUILD-OUT
section 9). The current `Message` array is text-only, so add a
small parallel card list in main.c:

```c
#define MAX_PERM_CARDS 32
typedef struct {
    MtPermEntry entry;   /* the card OWNS a copy; perms_pending_at()
                          * pointers are invalidated by the next
                          * poll/action, copies are not */
    int resolved;        /* greyed, buttons gone, once acted on */
    RECT once_rect, forever_rect, deny_rect; /* set every paint */
} PermCard;
static PermCard g_perm_cards[MAX_PERM_CARDS];
static int g_perm_card_count = 0;
```

- **Filling:** after any `perms_poll()`, walk
  `perms_pending_at(0..perms_pending_count()-1)`; for each entry
  whose `key` is not already in `g_perm_cards`, append a card with
  a copied entry. (Keys are the full log line; identical commands
  at different timestamps are different cards, correctly.)
- **Rendering:** in `paint()`, draw perm cards in the message area
  after the ordinary messages, in the same bottom-anchored stack
  (add their heights to `total`). Card body text comes from:
  ```c
  char text[PERMS_PROMPT_BUF];
  perms_format_prompt(&card->entry, text, sizeof text);
  ```
  That text already says, plainly, that the command is shown **as
  recorded** (collapsed to one line, capped at 511 characters, may
  not be the exact original) and, for a 511-char entry, that it
  was **probably truncated**. Do not paraphrase this away.
  Under the text, three buttons in a row, rects stored in the card
  as they are painted (the `g_tool_rects` pattern): `Allow once`,
  `Allow forever...`, `Deny`. Resolved cards draw the outcome line
  instead (see below) and no buttons.
- **Hit-testing:** in `WM_LBUTTONDOWN`, before/alongside `tool_at`,
  walk `g_perm_cards` newest-first and `PtInRect` the three rects;
  also track hover the same way if wanted (not required).

### Click actions

All three start by copying the card's entry (the card may be
re-sorted by the action itself):

- **Allow once**
  ```c
  static int perms_reissue(const char *cmd, void *ctx) {
      (void)ctx;
      return tether_call_shell(cmd);   /* 0 = in flight */
  }
  static MtPermEntry g_once_entry;     /* the in-flight allow-once */
  ```
  1. If `g_busy` or `perms_allow_once_in_flight()`, post a Tether
     card "one call at a time" and stop (same rule as `run_tool`).
  2. Pre-check for the honest refusal text:
     `perms_command_grantable(entry.command, why, sizeof why)`;
     when 0, show `why` in a Tether card and stop. (Begin would
     refuse too, and journal it; the pre-check exists so the user
     sees the reason in the window, not only in app.journal.)
  3. `perms_allow_once_begin(&entry, perms_reissue, NULL)`. On 1:
     keep the copy in `g_once_entry`, set `g_busy = 1`, mark the
     card "re-issued; the temporary grant is removed when the call
     finishes". On 0: Tether card "Allow once could not be done;
     the reason is in app.journal in the data folder."
  4. **Finish hook (required, this is what removes the grant):**
     in `WM_TETHER_RESULT`, before the generation check drops
     anything else:
     ```c
     if (perms_allow_once_in_flight() &&
         strcmp(res->tool, "shell_exec") == 0)
         perms_allow_once_finish(&g_once_entry);
     ```
     and the same call in `WM_TETHER_GONE` and in the Disconnect
     branch of `on_connect_click()`. Rationale, also in perms.h:
     the client is asynchronous, so the grant must outlive the
     *start* of the call or the server's check can race the
     removal and refuse the re-issue; it is removed the moment the
     call's result arrives. While it waits it is one exact-match
     line for one literal command, and the startup sweep bounds
     it if the process dies first.
- **Allow forever...** — the pattern must be *user-confirmed and
  editable* before anything is written, so reuse the input box
  with the `g_shell_armed` pattern:
  1. Set `g_perm_forever_card = <index>`, prefill `g_edit` with
     `entry.command` (the default: the exact command), set the
     hint line: "allow forever: edit the grant pattern if you
     want a prefix (end it with *), Enter writes it to grants.txt
     permanently, Escape cancels".
  2. In `edit_send()`, when that state is armed (check it before
     `g_shell_armed`): read the box text, call
     `perms_pattern_valid(text, why, ...)`; invalid → Tether card
     with `why`, nothing written, stay disarmed. Valid →
     `perms_allow_forever(&card_entry_copy, text)`; on 1 mark the
     card resolved with "allowed forever: `<pattern>` is now a
     permanent line in grants.txt".
  3. Escape in `edit_proc` cancels the armed state exactly like
     the shell arm.
- **Deny** — `perms_deny(&copy)`; mark the card resolved with
  "denied; nothing was written to grants.txt". Deny never touches
  grants.txt (test-proven: the file is not even created).

## 5. Rail badge

In `paint()`'s rail section, after the Connect/Update buttons and
before Tools, when `perms_pending_count() > 0`:

- draw a pill (accent fill, white text) `Permissions: N pending`
  with N = `perms_pending_count()`, store its rect in
  `g_perm_badge_rect`, and advance `ry` by ~30 so Tools shift down.
- Badge click: no navigation (prompts live in Chat); scroll/flash
  is optional. If no click behavior is wanted, do not store the
  rect; the badge is a count, not a control. It must appear and
  disappear purely from `perms_pending_count()` so it can never
  disagree with the cards.

## 6. Mode switch

The switch itself (BUILD-OUT section 11 sends Settings here for
the write path):

- Display: `perms_get_mode(buf, sizeof buf)` at startup and after
  each Connect; show it beside the control as
  `permission_mode: ask-first` (or `always-allow`).
- **Never silently:** a click arms a confirmation card in Chat:
  "Switch permission mode to always-allow? Every shell command
  will run without asking. The change is written to tether.conf,
  journaled, and takes effect on the next Connect." with
  Confirm / Cancel buttons (the PermCard button pattern, or a
  one-shot armed state like the shell arm). Only Confirm calls
  `perms_set_mode("always-allow")` / `("ask-first")` — pass exactly
  those literals; anything else is refused by the module and
  journaled as refused.
- After a successful write: if disconnected, one Tether card
  naming the new mode and "takes effect on the next Connect". If
  connected **and idle** (`g_tstate == 2 && !g_busy &&
  !perms_allow_once_in_flight() && !g_updating`), reconnect:
  `on_connect_click()` (disconnect), then `on_connect_click()`
  again (connect), and a card "permission mode is now X; the
  tether was reconnected so it applies now". If connected and
  busy, do **not** interrupt: the card says it takes effect on the
  next Connect.
- Caveat to keep in the card text or docs: the server also honors
  the `MUSE_TETHER_PERMISSION_MODE` environment override at load;
  if that is set, it wins over tether.conf for that server run.
  That is the server's test hook, not something the switch sets.

## 7. Kill switch

- Rail control under Check for updates: a stroked (not filled)
  button labeled `Kill switch`. Store `g_kill_rect`, hit-test like
  the other rail buttons.
- Click → `perms_engage_kill_switch()`. On 1, add a Tether card
  with this substance (path via
  `perms_data_path(buf, sizeof buf, "tether.stop")`):
  "Kill switch engaged: tether.stop now exists at <path>. The
  tether server will exit before handling its next request. To
  clear it, delete that file by hand; there is deliberately no
  button for that, so the switch is a deliberate act in both
  directions."
  Be accurate about timing: the server checks the stop file
  before handling a request, so an idle server exits on the next
  call, not necessarily this instant; `WM_TETHER_GONE` will land
  then and the existing handler takes the UI to disconnected.
  Do not fake an immediate disconnect.
- On 0: card "the kill switch file could not be created; see
  app.journal".
- There is **no** `perms_*` function that removes tether.stop.
  That absence is the design, not an omission.

## 8. Files in the data directory (Area E's set)

| File | Writer | Notes |
| --- | --- | --- |
| `permission-requests.log` | server (read-only here) | `<ts>\tPENDING\t<recorded command>`; recorded = collapsed to one line, max 511 chars |
| `grants.txt` | perms (append / remove own lines) | exact lines only; no suffix comments, no trailing spaces (the matcher tolerates neither) |
| `grants-transient.txt` | perms | companion: exact copies of transient allow-once lines; swept on startup |
| `perms-resolved.txt` | perms | app-side only: full log lines of resolved entries; the server never reads it |
| `tether.conf` | perms (mode key only) | all other lines preserved verbatim |
| `tether.stop` | perms (create only) | removal is manual, documented in the file itself |
| `app.journal` | perms (tag `perms`) | allow-once begin/complete/rollback, deny, allow-forever, mode writes and refusals, sweeps, kill switch |

## 9. What is NOT wired by this area

Windows runtime of the wired UI, the MSVC build, and a live
allow-once round trip against a real server all await JD's
workstation (BUILD-OUT section 13). Bench proof is the native
test suite (94/0) and warning-clean compiles, native and MinGW
`-c`, of `app/perms.c`.
