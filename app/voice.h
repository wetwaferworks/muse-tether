/* voice.h - voice dictation and voice commands (Area B).
 *
 * Speech comes from Eagle Ear C (github.com/wetwaferworks/
 * eagleear-c), loaded at runtime from eagle_ear.dll: no link-time
 * dependency, so a machine without the DLL, the model, or a
 * microphone simply runs with voice off and a plain status line
 * saying why (docs/BUILD-OUT.md section 6).
 *
 * Threading: the module owns one worker thread. Every Eagle Ear
 * engine and dictation call happens on that thread, per the
 * eagle_ear.h contract (one engine per process, engine calls from
 * one thread); the window only ever receives posted messages.
 *
 * Messages posted to the notify window given to voice_init:
 *   WM_VOICE_PARTIAL  lParam = char* (heap UTF-8; free with free())
 *                     Live preview text for the input box. A later
 *                     partial or the final replaces it.
 *   WM_VOICE_FINAL    lParam = char* (heap UTF-8; free with free())
 *                     One finished dictated phrase. The window puts
 *                     it in the input box; dictation never sends on
 *                     its own, the user still presses Send.
 *   WM_VOICE_COMMAND  lParam = VoiceCommand* (heap; free with
 *                     free()) A phrase that matched the command
 *                     grammar. The window announces it as a card
 *                     before running it.
 *   WM_VOICE_STATUS   wParam = VoiceStatus; lParam = 0, or a heap
 *                     char* detail line (free with free()) when a
 *                     specific failure has something more to say.
 * WM_APP + 1..+8 are taken (tether.h, update.h, and the window);
 * the voice messages start at +9.
 */
#ifndef MUSE_TETHER_VOICE_H
#define MUSE_TETHER_VOICE_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "voice_match.h" /* voice_match_command, the pure matcher */

#define WM_VOICE_PARTIAL (WM_APP + 9)
#define WM_VOICE_FINAL (WM_APP + 10)
#define WM_VOICE_COMMAND (WM_APP + 11)
#define WM_VOICE_STATUS (WM_APP + 12)

typedef enum {
    VOICE_ABSENT = 0, /* eagle_ear.dll not found or incomplete */
    VOICE_NO_MODEL,   /* DLL present, speech model not found/loadable */
    VOICE_NO_MIC,     /* model fine, no microphone available */
    VOICE_READY,      /* everything present, not listening */
    VOICE_LISTENING   /* microphone open, dictation running */
} VoiceStatus;

/* Payload of WM_VOICE_COMMAND. action/arg are exactly what
 * voice_match_command produced; phrase is the original final text
 * the user spoke, for the announcement card. */
typedef struct {
    char action[32];
    char arg[128];
    char phrase[512];
} VoiceCommand;

/* Start the voice module for the given notify window. Reads the
 * voice_dll, voice_model and voice_wake keys through app/config.
 * Never fails the app: returns 1 when the worker thread is running
 * (the status may still be a degraded one), 0 when voice is absent
 * or the module was already initialized. The current status is
 * posted as WM_VOICE_STATUS once the worker has probed. */
int voice_init(HWND notify);

/* Stop the worker thread and release the engine and the DLL.
 * Safe to call when voice is absent or was never initialized. */
void voice_shutdown(void);

/* Dictation toggle: start or stop dictation. The Mic button and
 * Ctrl+Alt+Space are click toggles... one click starts listening,
 * the next stops. Voice is not push-to-talk: holding a key or
 * button is neither needed nor read. Both functions are safe
 * no-ops when voice is degraded or already in the requested
 * state. Starting opens the engine lazily on first use. Results
 * arrive as the window messages above. */
void voice_start_dictation(void);
void voice_stop_dictation(void);

/* The current status. Also delivered as WM_VOICE_STATUS wParam
 * whenever it changes. */
VoiceStatus voice_status(void);

/* The specific line for the current status when the module has
 * one: which DLL stage failed (not found / would not load / an
 * export missing), which model folder was checked and which
 * file it lacks, or the microphone's own error. NULL when the
 * general voice_status_text line is the whole story. The pointer
 * is module-owned and valid until the next status change.
 * Surfaces that poll (the first-run checklist) should prefer
 * this over the general text when it is non-NULL, the same
 * choice the WM_VOICE_STATUS handler makes. */
const char *voice_status_detail(void);

/* The model directory the worker's probe resolved ("" before
 * the probe runs or when the DLL is absent). Lets the first-run
 * checklist probe the folder the engine will actually open
 * instead of guessing a location of its own. */
const char *voice_model_dir(void);

/* One plain-language line for a status, suitable for a card:
 * what voice can do right now, or what is missing and the remedy. */
const char *voice_status_text(VoiceStatus status);

#endif /* MUSE_TETHER_VOICE_H */
