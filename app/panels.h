/* panels.h - Area D: the workspace panels (docs/BUILD-OUT.md
 * sections 5 and 9, the Panel model).
 *
 * Three panel areas paint into the window's content region through
 * the house draw layer (draw.h) only:
 *
 *   PANELS_VIEW_SESSIONS  the sessions list (section 5 store, owned
 *                         by Area A; this module only lists it)
 *   PANELS_VIEW_FILES     a tree/list over the configured repo
 *                         directory (repo_dir, app/config.h) with a
 *                         read-only plain-text file viewer
 *   PANELS_VIEW_JOURNAL   tether.journal + app.journal from the data
 *                         directory, newest last, scrollable
 *   PANELS_VIEW_ACTIVITY  the same journals, presenting the tool-call
 *                         lines as activity (calls, results,
 *                         refusals)
 *
 * The window owns the rail and the view switcher; it forwards paint,
 * click and key events for the active panel view to this module and
 * acts on the PanelsAction a click or key reports back (New session
 * and Load are the window's/conversation layer's job, not this
 * module's: the sessions store can create a file, but switching the
 * live conversation to a session belongs to Area A and main.c).
 *
 * Scrolling and selection state live inside this module. Hit rects
 * are recomputed on every paint, exactly as main.c recomputes its
 * button rects on every paint, and panels_click answers from the
 * most recent paint's hit table, so panels_paint must be called with
 * the same region panels_click is describing.
 *
 * This header is platform-neutral C. Key codes are this module's own
 * (PANELS_KEY_*); the window translates its platform key events.
 */
#ifndef MUSE_TETHER_PANELS_H
#define MUSE_TETHER_PANELS_H

#include <stddef.h>

#include "draw.h"

typedef enum {
    PANELS_VIEW_SESSIONS = 0,
    PANELS_VIEW_FILES,
    PANELS_VIEW_JOURNAL,
    PANELS_VIEW_ACTIVITY
} PanelsView;

typedef enum {
    PANELS_ACTION_NONE = 0,
    /* The user asked for a new session (the New session affordance).
     * The window/Area A creates it and switches; this module has
     * already refreshed its list by the next paint. */
    PANELS_ACTION_NEW_SESSION,
    /* The user asked to load session_id (the Load affordance: a
     * click on a session row). session_id is filled in. */
    PANELS_ACTION_LOAD_SESSION
} PanelsActionKind;

typedef struct {
    PanelsActionKind kind;
    char session_id[64]; /* for PANELS_ACTION_LOAD_SESSION */
} PanelsAction;

/* Key codes panels_key understands. */
enum {
    PANELS_KEY_UP = 1,
    PANELS_KEY_DOWN,
    PANELS_KEY_PAGE_UP,
    PANELS_KEY_PAGE_DOWN,
    PANELS_KEY_HOME,
    PANELS_KEY_END,
    PANELS_KEY_ENTER,   /* activate the selection (Load in Sessions) */
    PANELS_KEY_REFRESH  /* re-read the underlying store/files */
};

/* ---------- lifecycle ---------- */

/* Load state: repo_dir through app/config.h, the data directory
 * through the server core's tether_data_dir (already linked into the
 * app), then a refresh of every view's data. Safe to call once at
 * startup; panels_refresh re-reads everything later. */
void panels_init(void);
void panels_shutdown(void);

/* Re-read sessions, the repo tree, and the journals from disk. The
 * window calls this on view switches and on PANELS_KEY_REFRESH. */
void panels_refresh(void);

/* ---------- view switching ---------- */

void panels_set_view(PanelsView view);
PanelsView panels_get_view(void);

/* ---------- events the window forwards ---------- */

/* Paint the active view into the content region (x, y, w, h) in the
 * draw layer's DIP coordinates. Records the hit table panels_click
 * answers from. */
void panels_paint(MtDraw *d, float x, float y, float w, float h);

/* A left click at (mx, my), in the same coordinates as the last
 * panels_paint region. Fills *out (when non-NULL) with the action
 * the window must perform, if any. Returns 1 when the click landed
 * on something the panel handled (selection, expand/collapse, a
 * scroll step), 0 when it landed on empty panel space. */
int panels_click(float mx, float my, PanelsAction *out);

/* A key press (PANELS_KEY_*). Fills *out like panels_click.
 * Returns 1 when the panel consumed the key. */
int panels_key(int key, PanelsAction *out);

/* Mouse-wheel steps (positive = up) over the active view. The
 * window forwards WM_MOUSEWHEEL for non-Chat views to this. */
void panels_wheel(int steps);

/* ---------- separable logic (unit-tested on the bench) ---------- */

#define PANELS_JOURNAL_TS_MAX 32
#define PANELS_JOURNAL_SOURCE_MAX 16
#define PANELS_JOURNAL_TOOL_MAX 64
#define PANELS_JOURNAL_ARGS_MAX 256
#define PANELS_JOURNAL_RESULT_MAX 512

/* One parsed journal line. tether.journal lines are
 * "ts \t tool \t args \t result"; app.journal lines written by the
 * app are "ts \t tool \t text" (the text lands in args, result
 * empty). Lines that do not start with a timestamp-shaped field are
 * kept whole as text in args with an empty ts, never dropped. */
typedef struct {
    char ts[PANELS_JOURNAL_TS_MAX];
    char source[PANELS_JOURNAL_SOURCE_MAX]; /* "tether" or "app" */
    char tool[PANELS_JOURNAL_TOOL_MAX];
    char args[PANELS_JOURNAL_ARGS_MAX];
    char result[PANELS_JOURNAL_RESULT_MAX];
} PanelsJournalEntry;

/* Parse one line (with or without the trailing newline). Returns 1
 * when the line was non-empty and *out was filled. */
int panels_parse_journal_line(const char *line, const char *source,
                              PanelsJournalEntry *out);

/* Load a journal file, appending entries to out[0..max). Returns the
 * number of entries appended (0 when the file is missing). The file
 * is read bounded (at most 1 MiB from the end is considered the
 * newest content if a journal ever grows past that). */
int panels_journal_load_file(const char *path, const char *source,
                             PanelsJournalEntry *out, int max);

/* 1 when the entry belongs in the Activity view: a tether.journal
 * line whose tool field names a call (server lifecycle lines, tool
 * "server", are journal-only). */
int panels_journal_entry_is_activity(const PanelsJournalEntry *e);

/* 1 when the entry records a refusal or an error: its result (or
 * args, for app lines) says "refused", carries a "PENDING" marker,
 * or starts with "error". Case-insensitive, plain substring rules,
 * stated here so the presentation never guesses beyond them. */
int panels_journal_entry_is_refusal(const PanelsJournalEntry *e);

/* 1 when the bytes look binary: a NUL in the sampled bytes, per the
 * usual text-file heuristic. Empty input is text. */
int panels_text_is_binary(const unsigned char *data, size_t len);

/* Outcome of a bounded text-file read for the Files viewer. */
typedef enum {
    PANELS_FILE_OK = 0,       /* buf holds the file's text */
    PANELS_FILE_BINARY,       /* do not render; say it is binary */
    PANELS_FILE_TOO_LARGE,    /* do not render; say its size */
    PANELS_FILE_UNREADABLE    /* open failed */
} PanelsFileRead;

/* Read at most cap-1 bytes of path into buf (NUL-terminated).
 * Files larger than PANELS_FILE_MAX_BYTES are not read at all.
 * *out_size (when non-NULL) receives the true file size when it
 * could be determined, so the panel can state it honestly. */
#define PANELS_FILE_MAX_BYTES (256 * 1024)
PanelsFileRead panels_read_text_file(const char *path, char *buf,
                                     size_t cap, long *out_size);

#endif /* MUSE_TETHER_PANELS_H */
