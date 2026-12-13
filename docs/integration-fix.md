# Integration: the self-update disconnect fix (crew: fix, branch buildout/fix)

## What was wrong (confirmed by reading, not assumed)

`on_update_click` in `app/main.c` (line ~279 on main c45c07f) called
`tether_disconnect()` unconditionally whenever `g_tstate == 2`, before
`update_start()` ran. `app/update.c` then had a single thread that
fetched, compared, and, when `HEAD == origin/main`, posted "You are up
to date" and finished with `UPDATE_UP_TO_DATE`. There was no second
path in the check phase: the disconnect had already happened at click
time. JD, already at the latest commit, clicked Check for updates and
lost his server connection for nothing.

## What lands in update.c / update.h (this branch, no main.c change)

- `update_check_start(HWND)` : side-effect-free check. Resolve
  checkout, `git fetch`, compare `HEAD` with `origin/main`, done.
  Never disconnects, never pulls, never builds.
  `WM_TETHER_UPDATE_DONE` wParam is one of `UPDATE_UP_TO_DATE`,
  `UPDATE_BEHIND` (behind and fast-forwardable; new outcome, value 3),
  or `UPDATE_FAILED` (including diverged: stopped untouched).
- `update_apply_start(HWND)` : its own user-initiated operation.
  Re-fetches and re-compares (so a stale check cannot disconnect
  anyone: if it is up to date or diverged by apply time, it finishes
  with no disconnect). Only when still behind and fast-forwardable
  does it request a disconnect, then `git pull --ff-only`, set the
  running exe aside, `build.bat`, place the built binaries in the
  app's own working directory, relaunch, restore (below). A failed
  build keeps the existing rollback: the previous exe is put back
  and the running instance stays up.
- `update_start(HWND)` is kept as a legacy alias for
  `update_check_start()`. It no longer applies anything in one click.
- `update_is_running()` reports whether a check or apply is running.
- No new source files. `app/update.c` is already in `build.bat`,
  `CMakeLists.txt`, and `tests/build-check.sh`; the coordinator
  needs no build-file change for this area.

## The disconnect seam (exact)

The update worker thread never calls `tether_disconnect()` itself.
At the one justified moment (apply, confirmed behind, about to pull)
it does:

```c
SendMessageW(g_notify, WM_TETHER_UPDATE_DISCONNECT, 0, 0);
```

`WM_TETHER_UPDATE_DISCONNECT` is `WM_APP + 6`. Because it is sent,
not posted, the handler below runs synchronously on the window's own
thread, exactly where `tether_disconnect()` has always been called
from, and the worker waits for the answer before pulling anything.
The handler returns an `LRESULT`:

- `UPDATE_DISC_WAS_CONNECTED` (1): it was connected, now it is not.
  The apply proceeds and will leave the restore marker.
- `UPDATE_DISC_WAS_IDLE` (2): it was not connected. The apply
  proceeds; no restore marker is left.
- `UPDATE_DISC_REFUSED` (0): the window would not disconnect (for
  example a connection attempt or a tool call is in flight). The
  apply aborts before changing anything; the checkout is not pulled.

A failed apply that *had* disconnected (pull, exe-aside, build, or
relaunch failure) clears the restore marker and posts
`WM_TETHER_UPDATE_RECONNECT` (`WM_APP + 7`) to the still-running
window, asking it to reconnect in place.

## Restore after relaunch (exact)

The apply writes, through `app/config.h` only, the one-shot key
`update_restore_connect=1` in `tether-app.conf` immediately before a
successful relaunch, and only when the disconnect reported
`WAS_CONNECTED`. The relaunched instance calls
`update_consume_restore_connect()` once at startup: it returns 1
exactly once, clearing the key *before* returning, so a crash or a
failed reconnect cannot loop. With the startup hook in section 3
wired, restore is automatic: the new instance reconnects on its own.
Without that hook, the relaunched instance is exactly one click from
restored (the rail's Connect button); the marker stays in the config
until a hooked instance consumes it or the owner deletes the line.
That is the implemented behavior, stated plainly: auto-restore in
the update module plus the documented hook; one click until the
coordinator wires the hook.

## Coordinator wiring for app/main.c (apply verbatim)

### 1. Add one global, beside `g_updating`

```c
static int g_update_behind = 0; /* a check found an update; next
                                 * update click applies it */
```

### 2. Replace the whole body of `on_update_click` with this

```c
static void on_update_click(void) {
    if (g_updating) return;
    /* No disconnect here, ever. A check is side-effect-free; the
     * disconnect, when one is needed at all, is requested by the
     * apply flow itself at the moment it is about to pull, through
     * WM_TETHER_UPDATE_DISCONNECT below. */
    if (g_update_behind) {
        if (update_apply_start(g_hwnd) == 0) {
            g_updating = 1;
        } else {
            add_message(KIND_TETHER, "Update",
                        "An update check or apply is already running.");
        }
    } else {
        if (update_check_start(g_hwnd) == 0) {
            g_updating = 1;
        } else {
            add_message(KIND_TETHER, "Update",
                        "An update check or apply is already running.");
        }
    }
    refresh();
}
```

### 3. Startup restore hook: add this function anywhere after
`on_connect_click`, and call it in `wWinMain` immediately after
`UpdateWindow(g_hwnd);`

```c
static void maybe_restore_after_update(void) {
    /* One-shot: set by the previous instance only when it
     * disconnected a live connection to apply an update and then
     * relaunched into this one. Consuming clears the marker. */
    if (update_consume_restore_connect() && g_tstate == 0)
        on_connect_click();
}
```

```c
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    maybe_restore_after_update();
```

### 4. Add these two cases to `wnd_proc`, beside the existing
`WM_TETHER_UPDATE_STEP` / `WM_TETHER_UPDATE_DONE` cases

```c
        case WM_TETHER_UPDATE_DISCONNECT: {
            /* Sent (not posted) by the apply worker, only after it
             * confirmed the checkout is behind and fast-forwardable.
             * Runs on this thread; the worker waits for the return. */
            if (g_tstate == 1 || g_busy) return UPDATE_DISC_REFUSED;
            if (g_tstate != 2) return UPDATE_DISC_WAS_IDLE;
            tether_disconnect();
            g_tstate = 0;
            g_busy = 0;
            g_shell_armed = 0;
            set_status("not connected");
            add_message(KIND_TETHER, "Tether",
                        "Disconnected for the update: the rebuild also "
                        "replaces tether-server.exe, which cannot be "
                        "overwritten while it is running. The new "
                        "version will reconnect on its own.");
            InvalidateRect(hwnd, NULL, FALSE);
            return UPDATE_DISC_WAS_CONNECTED;
        }
        case WM_TETHER_UPDATE_RECONNECT:
            /* A failed apply that had disconnected left this
             * instance running; reconnect it in place. */
            if (g_tstate == 0) on_connect_click();
            return 0;
```

### 5. Replace the existing `WM_TETHER_UPDATE_DONE` case with this

```c
        case WM_TETHER_UPDATE_DONE:
            g_updating = 0;
            if (wp == UPDATE_BEHIND) {
                /* Nothing was changed or disconnected. The next
                 * update click is the apply click. */
                g_update_behind = 1;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            g_update_behind = 0;
            if (wp == UPDATE_RELAUNCHING) {
                /* The new binary is already starting; step aside. */
                DestroyWindow(hwnd);
                return 0;
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
```

### 6. Optional but recommended: name the apply click in `paint`

In the Check for updates button block, replace the `label`
assignment with:

```c
        const char *label = g_updating ? "Checking for updates..."
                          : g_update_behind ? "Update now"
                                            : "Check for updates";
```

Without this, the flow still works; the button simply keeps saying
"Check for updates" for the apply click, and the step cards in the
window explain which phase is running.

### 7. Optional config-key bookkeeping (coordinator's pen)

`app/config.h`'s "Keys in use" comment may gain
`update_restore_connect`. The update module reads and writes it only
through `mt_config_get` / `mt_config_set`; nothing parses the file
privately. No code change is needed if the comment is left alone.

## Behavior after wiring, end to end

1. Connected, up to date: click Check for updates. Fetch and compare
   only; the up-to-date card posts; the connection stays up.
2. Connected, behind: click Check for updates. The behind card posts
   (button now reads "Update now"); the connection stays up. Click
   Update now. The apply re-checks, the window disconnects at the
   pull, the checkout pulls fast-forward only, the app rebuilds,
   relaunches from the folder it runs from, and the new instance
   consumes the marker and reconnects on its own.
3. Behind, then the checkout is fixed by hand before Update now: the
   apply re-check finds it up to date or diverged and stops with no
   disconnect and no pull.
4. Build fails mid-apply: the previous exe is restored, this
   instance keeps running, and the window reconnects in place via
   `WM_TETHER_UPDATE_RECONNECT`.
5. Diverged checkout: both phases stop untouched, before any
   disconnect, with the existing explanatory card.

## Proof on this branch (bench)

- `x86_64-w64-mingw32-gcc-win32 -std=c17 -Wall -Wextra -O2 -c
  app/update.c`: clean.
- `tests/build-check.sh` and `tests/smoke.sh`: see the crew's final
  report for the exact runs on this branch.
- NOT claimed: the end-to-end update cycle (disconnect timing,
  rebuild under MSVC, relaunch, marker consume, reconnect) is
  Windows-runtime behavior and awaits JD's workstation.
