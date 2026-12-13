/* update.h - self-update for developer installs of Muse Tether.
 *
 * JD's ask (Dec 13, 2026): the app should be able to fetch the new
 * repository, rebuild itself, and relaunch itself. This is the
 * developer-install shape, for a machine where the app was built
 * from a git checkout with build.bat: a "Check for updates" button
 * runs git fetch in that checkout, and when origin/main is ahead it
 * pulls, rebuilds, and relaunches into the new binary. Every step
 * is user-initiated and reported in the window; nothing is silent,
 * and a failed build leaves the current version running.
 *
 * The general release shape (download a prebuilt binary and swap it
 * in) is planned separately; see BUILDING.md.
 *
 * Messages posted to the notify window:
 *   WM_TETHER_UPDATE_STEP  lParam = char* (heap; a status line for
 *                          the window's message area; free with free())
 *   WM_TETHER_UPDATE_DONE  wParam = one of the UPDATE_* outcomes
 */
#ifndef MUSE_TETHER_UPDATE_H
#define MUSE_TETHER_UPDATE_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define WM_TETHER_UPDATE_STEP (WM_APP + 4)
#define WM_TETHER_UPDATE_DONE (WM_APP + 5)

#define UPDATE_UP_TO_DATE 0
#define UPDATE_FAILED 1     /* stayed on the current version */
#define UPDATE_RELAUNCHING 2 /* new binary started; the window exits */

#define UPDATE_REPO_DIR_MAX 1024

/* Start an update check in the background. Returns 0 when started,
 * -1 when one is already running. The checkout to update comes from
 * repo_dir in tether-app.conf in the Muse Tether data directory;
 * on first run it defaults to the folder the app executable lives
 * in (build.bat builds the app into the checkout root) and is
 * recorded there so the owner can change it. */
int update_start(HWND notify);

#endif /* MUSE_TETHER_UPDATE_H */
