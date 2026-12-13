# Integration: Area A (Conversation Layer)

Branch `buildout/a`. Files added by this crew, and only these:
`app/agent.c`, `app/agent.h`, `app/session.c`, `app/session.h`,
`tests/test_session.c`, `docs/integration-a.md`.
Nothing else was touched. Everything below is what the coordinator
wires into `app/main.c` and the build files (the coordinator's pen).

## Build-file additions (coordinator)

- `build.bat` (app cl line) and `CMakeLists.txt`
  (`muse-tether-app` sources): add `app\agent.c` and
  `app\session.c` (CMake: `app/agent.c`, `app/session.c`).
  No new libraries: agent/session use kernel32 (already implicit),
  libc, and the already-linked `app/config.c` + `server/core.c`.
- `tests/build-check.sh`:
  - Add `app/agent.c app/session.c` to the app cross-compile
    command's source list.
  - Add a native test step:
    ```sh
    echo "== session store, native unit test =="
    if gcc -std=c17 -Wall -Wextra -O2 -o build/test_session \
            tests/test_session.c app/session.c app/config.c \
            server/core.c server/json.c \
            && ./build/test_session > build/test-session-latest.log 2>&1; then
        pass "session store unit test ($(grep -c '^PASS' build/test-session-latest.log) checks)"
    else
        fail "session store unit test (see build/test-session-latest.log)"
    fi
    ```
    Note: `app/config.c` and `server/core.c` emit pre-existing
    `-Wformat-truncation` notes under the bench gcc with `-O2`
    fortify (they are on main, not this branch); `app/session.c`,
    `app/agent.c` and `tests/test_session.c` themselves are
    warning-clean under `gcc -std=c17 -Wall -Wextra` and under the
    bench MinGW (`x86_64-w64-mingw32-gcc-win32 -c`).

## Window messages (agent.h)

Taken ids checked before choosing: `WM_APP + 1..3` in
`app/tether.h`, `WM_APP + 4..5` in `app/update.h`, none in
`app/main.c`. Area A takes:

| Message | Value | Payload |
| --- | --- | --- |
| `WM_AGENT_LINE` | `WM_APP + 20` | `lParam = char*` heap, one stdout line, no trailing newline; window frees with `free()` |
| `WM_AGENT_ACTIVITY` | `WM_APP + 21` | `lParam = char*` heap, one stderr line; window frees with `free()` |
| `WM_AGENT_DONE` | `WM_APP + 22` | `lParam = MtAgentDone*` heap; window frees `done->text` then the struct, both with `free()` |
| `WM_AGENT_GONE` | `WM_APP + 23` | `wParam =` exit code; session mode only, process died between turns |

## main.c hooks (exact)

### Includes and state

```c
#include "agent.h"
#include "session.h"
```

Add message kinds for the in-progress assistant card and activity
lines, e.g. `KIND_AGENT` and `KIND_ACTIVITY`, plus:

- `static char g_session_id[64]` — the active session.
- `static int g_agent_running` — mirror of `agent_is_running()`.
- `static int g_agent_card` — index in `g_messages` of the
  in-progress assistant card, or -1. The card model copies text
  into a fixed `Message.text[8192]`, so streamed lines are
  appended to that card's text (truncation notice is already the
  model's behavior) and the full turn text arrives again in
  `WM_AGENT_DONE` for the session append.

### Lifecycle

- `WM_CREATE` (or just after): resolve the active session:
  ```c
  if (!mt_config_get("active_session", g_session_id, sizeof g_session_id) ||
      !session_exists) /* load probe below */
      mt_session_create(g_session_id, sizeof g_session_id);
  ```
  Concretely: `mt_session_load(g_session_id, &t, &n)` returning 0
  means create a fresh one. Then replay the loaded turns as cards
  (user turns `KIND_USER`, assistant turns a new agent kind,
  `tether`/`tool` turns with their stored labels), and
  `mt_session_free(t, n)`. main.c already includes neither header
  today; `mt_config_get` needs `#include "config.h"` as well.
- `WM_DESTROY`: call `agent_shutdown()` before `PostQuitMessage`.

### Sending (replace the honest-placeholder branch in edit_send)

The shell-armed branch is unchanged. The normal branch becomes:

```c
add_message(KIND_USER, "You", utf8);
mt_session_append(g_session_id, "user", "You", utf8,
                  image_name_for_turn /* Area C seam, "" when none */);
/* Area C seam: image file paths for this turn, or NULL/0. */
const char *imgs[8]; int nimgs = 0; /* filled by Area C wiring */
int rc = agent_start(g_hwnd, utf8, imgs, nimgs);
if (rc == AGENT_NOT_CONFIGURED) {
    char txt[512];
    agent_not_configured_text(txt, sizeof txt);
    add_message(KIND_TETHER, "Tether", txt);
    mt_session_append(g_session_id, "tether", "Tether", txt, "");
} else if (rc == AGENT_BUSY) {
    add_message(KIND_TETHER, "Tether",
                "An agent reply is still running; Stop ends it.");
} else if (rc == AGENT_OK) {
    g_agent_running = 1;
    /* add the empty in-progress assistant card; remember its index */
}
```

Persistence rule (section 4): the user turn is appended at send
time (above); the assistant turn is appended at `WM_AGENT_DONE`
(below), so a crash mid-turn loses nothing already written.

### Message handlers in wnd_proc

```c
case WM_AGENT_LINE: {
    char *line = (char *)lp;
    if (line) {
        /* append line + '\n' to the in-progress card's text */
        free(line);
        InvalidateRect(hwnd, NULL, FALSE);
    }
    return 0;
}
case WM_AGENT_ACTIVITY: {
    char *line = (char *)lp;
    if (line) {
        add_message(KIND_ACTIVITY, "agent", line); /* dim styling */
        free(line);
        InvalidateRect(hwnd, NULL, FALSE);
    }
    return 0;
}
case WM_AGENT_DONE: {
    MtAgentDone *done = (MtAgentDone *)lp;
    if (done) {
        g_agent_running = 0;
        /* Finalize the in-progress card with done->text. Then: */
        if (done->spawn_failed) {
            add_message(KIND_TETHER, "Tether", done->error);
        } else {
            if (done->stopped)
                /* append "\n[stopped]" marker to the card text */;
            if (done->exit_code != 0)
                /* append a dim line to the card:
                   "agent exited with code N" */;
            mt_session_append(g_session_id, "assistant", "Muse",
                              done->text, "");
            if (done->stopped)
                mt_session_append(g_session_id, "tether", "Tether",
                                  "Turn stopped by the user.", "");
        }
        free(done->text);
        free(done);
        InvalidateRect(hwnd, NULL, FALSE);
    }
    return 0;
}
case WM_AGENT_GONE:
    add_message(KIND_TETHER, "Tether",
                "The session agent process exited between turns; "
                "the next message starts it again.");
    return 0;
```

Notes for the wiring:

- `done->images_delivered` is `AGENT_IMAGES_ARGS`,
  `AGENT_IMAGES_STDIN`, or `AGENT_IMAGES_NONE`. When a turn had
  images and the value is `AGENT_IMAGES_NONE` (can happen only if
  a future carriage change drops delivery), the card must say the
  agent was not given the images. With the current runner, images
  passed to `agent_start` are always delivered one of the two
  ways; on a reused session-mode process they go by the stdin
  listing (`AGENT_IMAGES_STDIN`), because `--image` arguments
  exist only at spawn.
- Spawn failure still returns `AGENT_OK` from `agent_start` and
  arrives as `WM_AGENT_DONE` with `spawn_failed = 1`,
  `exit_code = -1`, and `error[]` naming the Windows error and the
  Settings remedy. No assistant turn is appended for it.

### Paint / click needs

- A **Stop** control, visible only while `g_agent_running`:
  suggested placement is a small button in the input row, right
  side (the input row currently has no button rects; add
  `g_stop_rect` computed in `paint()` beside the input shell, hit
  in `WM_LBUTTONDOWN` and hover like the other buttons). Its
  click handler is exactly `agent_stop();`.
- Esc while a turn is in flight also calls `agent_stop()`
  (section 11 assigns Esc to Area A's stop; the existing Esc
  handling for the armed shell command stays first when armed).
  The edit control's proc currently swallows Esc only when armed;
  route the in-flight case from there or from the main proc.
- Activity lines (`WM_AGENT_ACTIVITY`) paint dim (reuse
  `COL_DIM`); no click behavior.
- No new colors, no drawing outside `draw.h`: Area A needs none.

### Config keys (all read through app/config.h, section 8)

`agent_command`, `agent_args`, `agent_mode` (`oneshot` default /
`session`), `agent_turn_marker` (default `<<tether-turn-end>>`),
`agent_idle_ms` (default 1500), `active_session` (written by
`mt_session_create`, read at startup). No new keys.

### Session store notes for Area D

`app/session.h` is the contract exactly as section 5 specifies.
`mt_session_create` also writes `active_session` through
`mt_config_set`. Ids are validated (no separators / `..`) before
becoming file names. Image files beside a session
(`<session base>.img<N>.<ext>`) are Area C's files; the store only
carries the referenced name in the turn's `image` field.

## What is NOT in this branch

- Session mode is landed (see agent.h), but it is bench-verified
  only by cross-compilation; its runtime behavior (marker, idle
  timeout, respawn) awaits the workstation like everything else.
- No changes to `app/main.c`, `build.bat`, `CMakeLists.txt`, or
  `tests/build-check.sh` — by design; the hooks above are the ask.
