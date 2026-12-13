/* agent.h - the conversation layer's agent runner (BUILD-OUT
 * section 4).
 *
 * One configured agent process at a time (section 3): agent_command
 * and agent_args in tether-app.conf, read only through app/config.h,
 * plus agent_mode (oneshot, the default, or session),
 * agent_turn_marker and agent_idle_ms.
 *
 * Oneshot mode: each message spawns the command once. The message
 * is written to the process's stdin; when agent_args contains the
 * token {prompt} the token is removed and the message is also
 * appended as the final argument. Stdout streams into the
 * in-progress turn line by line, stderr streams in as activity
 * lines, and the turn completes when the process exits; a non-zero
 * exit code is reported honestly in the completion.
 *
 * Images (section 7 carriage): the window passes the current
 * turn's image file paths to agent_start(). When agent_args
 * contains {images}, each path goes on the command line as
 * --image <path>; otherwise the paths are listed at the end of the
 * stdin message under a plain [attached images] heading. The
 * completion says which carriage was used (MtAgentDone.
 * images_delivered) so the window never claims the agent saw
 * images it was not given.
 *
 * Session mode (stretch, landed): one long-lived process. The
 * message plus a newline goes to its stdin; the turn ends when a
 * line equal to agent_turn_marker arrives (the marker line itself
 * is not conversation) or the stream has been quiet for
 * agent_idle_ms. If the process exits mid-turn the turn completes
 * with its exit code; if it exits between turns the window gets
 * WM_AGENT_GONE and the next send respawns it.
 *
 * No fake replies: when no agent is configured, agent_start
 * returns AGENT_NOT_CONFIGURED and the window keeps the honest
 * status card (agent_not_configured_text names the remedy). This
 * module never invents assistant text; every line it delivers came
 * from the agent process's own stdout.
 *
 * Messages posted to the notify window (heap payloads, in the
 * established style of tether.h / update.h; WM_APP + 1..5 are
 * taken by those modules, +20..23 are this module's):
 *   WM_AGENT_LINE     lParam = char* (heap; one stdout line,
 *                     no trailing newline; free with free())
 *   WM_AGENT_ACTIVITY lParam = char* (heap; one stderr line;
 *                     free with free())
 *   WM_AGENT_DONE     lParam = MtAgentDone* (heap; free its text
 *                     with free(), then the struct with free())
 *   WM_AGENT_GONE     wParam = exit code (session mode only: the
 *                     long-lived process exited between turns)
 */
#ifndef MUSE_TETHER_AGENT_H
#define MUSE_TETHER_AGENT_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stddef.h>

#define WM_AGENT_LINE (WM_APP + 20)
#define WM_AGENT_ACTIVITY (WM_APP + 21)
#define WM_AGENT_DONE (WM_APP + 22)
#define WM_AGENT_GONE (WM_APP + 23)

#define AGENT_OK 0
#define AGENT_BUSY (-1)            /* a turn is already in flight */
#define AGENT_NOT_CONFIGURED (-2)  /* agent_command is empty */
#define AGENT_BAD_ARGS (-3)        /* no message supplied */

#define AGENT_IMAGES_NONE 0        /* no images, or none delivered */
#define AGENT_IMAGES_ARGS 1        /* delivered as --image arguments */
#define AGENT_IMAGES_STDIN 2       /* listed under [attached images] */

typedef struct {
    int exit_code;        /* process exit code; -1 when it could not start */
    int stopped;          /* 1 when agent_stop() ended this turn */
    int spawn_failed;     /* 1 when the process could not be started */
    int images_delivered; /* one of AGENT_IMAGES_* for this turn */
    char *text;           /* heap; the turn's full stdout, lines joined
                           * with '\n'; free with free() */
    char error[512];      /* plain-language failure when spawn_failed */
} MtAgentDone;

/* 1 when agent_command is configured (non-empty). */
int agent_is_configured(void);

/* The honest no-agent card text, naming the remedy, into out. */
void agent_not_configured_text(char *out, size_t out_len);

/* Start one turn. image_paths / image_count may be NULL / 0.
 * Returns AGENT_OK when the turn is in flight (its lines and its
 * completion arrive as window messages), otherwise one of the
 * negative AGENT_* codes and no messages are posted. */
int agent_start(HWND notify, const char *message_utf8,
                const char *const *image_paths, int image_count);

/* Kill only the in-flight agent process (in session mode, the
 * long-lived process; the next send respawns it). The partial turn
 * is kept: WM_AGENT_DONE still arrives, with stopped = 1.
 * Safe to call when nothing is running. */
void agent_stop(void);

/* 1 while a turn is in flight. */
int agent_is_running(void);

/* Kill any agent process and release the module's state, without
 * posting further messages. Call at window shutdown. */
void agent_shutdown(void);

#endif /* MUSE_TETHER_AGENT_H */
