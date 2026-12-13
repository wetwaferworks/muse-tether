/* update.h - self-update for developer installs of Muse Tether.
 *
 * JD's ask (Dec 13, 2026): the app should be able to fetch the new
 * repository, rebuild itself, and relaunch itself. This is the
 * developer-install shape, for a machine where the app was built
 * from a git checkout with build.bat. Every step is user-initiated
 * and reported in the window; nothing is silent, and a failed build
 * leaves the current version running.
 *
 * CHECK / APPLY SPLIT (the disconnect fix, Dec 13, 2026):
 * The original single flow disconnected the tether server at click
 * time, before it knew whether there was anything to apply, so an
 * up-to-date check cost JD his connection for nothing. The flow is
 * now two separate operations:
 *
 *   update_check_start()  Side-effect-free. Resolves the checkout,
 *                         fetches, and compares HEAD with
 *                         origin/main only. It never disconnects,
 *                         never pulls, never builds. Outcomes:
 *                         UPDATE_UP_TO_DATE, UPDATE_BEHIND (behind
 *                         and fast-forwardable), UPDATE_FAILED
 *                         (includes diverged: stopped untouched).
 *   update_apply_start()  Only meaningful after a check reported
 *                         UPDATE_BEHIND, and started by its own
 *                         user click. It re-fetches and re-compares
 *                         (state may have changed), and only when
 *                         the checkout is still behind and
 *                         fast-forwardable does it ask the window
 *                         to disconnect (see below), then pull
 *                         --ff-only, build, and relaunch.
 *
 * THE DISCONNECT SEAM: the update worker thread never touches the
 * tether connection itself. At the one moment a disconnect is
 * actually needed (apply, confirmed behind, about to pull) it
 * sends the notify window WM_TETHER_UPDATE_DISCONNECT with
 * SendMessageW, so the disconnect runs on the window's own thread,
 * exactly where tether_disconnect() has always been called from.
 * The window's handler disconnects if connected, updates its own
 * connection state, and returns one of:
 *   UPDATE_DISC_WAS_CONNECTED  it was connected; now it is not
 *   UPDATE_DISC_WAS_IDLE       it was not connected; nothing to do
 *   UPDATE_DISC_REFUSED        the window would not disconnect;
 *                              the apply aborts before changing
 *                              anything (no pull has happened yet)
 * If there is no notify window, the apply proceeds as WAS_IDLE.
 *
 * RESTORE AFTER RELAUNCH: if (and only if) the disconnect above
 * reported WAS_CONNECTED, the apply writes the one-shot config key
 * update_restore_connect=1 (through app/config.h) before starting
 * the new binary, and journals that it did. The new instance calls
 * update_consume_restore_connect() once at startup: it returns 1
 * exactly once (the key is cleared before returning, so a crash or
 * a failed reconnect cannot loop) and the window then reconnects
 * itself (the coordinator's wiring is specified exactly in
 * docs/integration-fix.md). If the build or the relaunch fails
 * after a disconnect, the marker is cleared again and the worker
 * instead posts WM_TETHER_UPDATE_RECONNECT to the still-running
 * window, asking it to reconnect in place.
 *
 * The general release shape (download a prebuilt binary and swap it
 * in) is planned separately; see BUILDING.md.
 *
 * Messages posted to the notify window:
 *   WM_TETHER_UPDATE_STEP       lParam = char* (heap; a status line
 *                               for the window's message area; free
 *                               with free())
 *   WM_TETHER_UPDATE_DONE       wParam = one of the UPDATE_*
 *                               outcomes below
 *   WM_TETHER_UPDATE_DISCONNECT sent (SendMessageW) by the apply
 *                               worker; see above. Not posted.
 *   WM_TETHER_UPDATE_RECONNECT  posted after a failed apply that had
 *                               disconnected; the window reconnects
 *                               if it is currently disconnected.
 */
#ifndef MUSE_TETHER_UPDATE_H
#define MUSE_TETHER_UPDATE_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define WM_TETHER_UPDATE_STEP (WM_APP + 4)
#define WM_TETHER_UPDATE_DONE (WM_APP + 5)
#define WM_TETHER_UPDATE_DISCONNECT (WM_APP + 6)
#define WM_TETHER_UPDATE_RECONNECT (WM_APP + 7)

#define UPDATE_UP_TO_DATE 0
#define UPDATE_FAILED 1     /* stayed on the current version */
#define UPDATE_RELAUNCHING 2 /* new binary started; the window exits */
#define UPDATE_BEHIND 3     /* check only: behind and fast-forwardable;
                             * nothing was changed or disconnected */

/* Return values of the WM_TETHER_UPDATE_DISCONNECT handler. */
#define UPDATE_DISC_REFUSED 0
#define UPDATE_DISC_WAS_CONNECTED 1
#define UPDATE_DISC_WAS_IDLE 2

#define UPDATE_REPO_DIR_MAX 1024

/* tether-app.conf key carrying the one-shot restore marker. */
#define UPDATE_RESTORE_KEY "update_restore_connect"

/* Start a side-effect-free update check in the background. Returns
 * 0 when started, -1 when a check or apply is already running. The
 * checkout comes from repo_dir in tether-app.conf; on first run it
 * defaults to the folder the app executable lives in and is
 * recorded there so the owner can change it. The connection is
 * never touched by a check, whatever the outcome. */
int update_check_start(HWND notify);

/* Start applying an update in the background: re-check, disconnect
 * through the window only if still behind and fast-forwardable,
 * pull --ff-only, build into the app's own working directory (the
 * folder the current executable runs from; see update.c), relaunch,
 * and mark the new instance to restore the connection when the old
 * one was disconnected for the apply. Returns 0 when started, -1
 * when a check or apply is already running. */
int update_apply_start(HWND notify);

/* Legacy name kept for compatibility: a check, exactly as
 * update_check_start(). Older callers that treated this as
 * check-and-apply in one click must switch to the two-step flow;
 * see docs/integration-fix.md. */
int update_start(HWND notify);

/* 1 while a check or an apply is running, else 0. */
int update_is_running(void);

/* One-shot restore marker for a relaunched instance. Returns 1
 * exactly once after an apply that disconnected a live connection
 * relaunched the app (the marker is cleared as it is consumed);
 * returns 0 in every other case. The window calls this once at
 * startup and reconnects when it returns 1. */
int update_consume_restore_connect(void);

#endif /* MUSE_TETHER_UPDATE_H */
