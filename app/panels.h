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
 *   PANELS_VIEW_TASKS     the task system: the tasks under the data
 *                         directory's tasks folder, each a code, a
 *                         state, and a thread folded from its
 *                         task.jsonl; Reply is the one write
 *                         affordance and goes through the server's
 *                         task_reply tool like any other call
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
    PANELS_VIEW_ACTIVITY,
    /* The task system view, appended so every existing value
     * keeps its meaning (the window's Browser view appendage is
     * the precedent). */
    PANELS_VIEW_TASKS
} PanelsView;

typedef enum {
    PANELS_ACTION_NONE = 0,
    /* The user asked for a new session (the New session affordance).
     * The window/Area A creates it and switches; this module has
     * already refreshed its list by the next paint. */
    PANELS_ACTION_NEW_SESSION,
    /* The user asked to load session_id (the Load affordance: a
     * click on a session row). session_id is filled in. */
    PANELS_ACTION_LOAD_SESSION,
    /* The user asked to reply to the selected task (the Tasks
     * view's Reply affordance). task_code is filled in; the
     * window arms its input box and sends the text with
     * task_reply, which passes through the server's permission
     * gates exactly like any other caller's. */
    PANELS_ACTION_TASK_REPLY
} PanelsActionKind;

typedef struct {
    PanelsActionKind kind;
    char session_id[64]; /* for PANELS_ACTION_LOAD_SESSION */
    char task_code[16];  /* for PANELS_ACTION_TASK_REPLY */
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

/* Like panels_wheel, but the wheel event's point (same coordinates
 * as the last panels_paint region) chooses the sub-area it scrolls:
 * in the Files view, the open-file viewer or the tree, whichever is
 * under the point. Other views behave exactly as panels_wheel. */
void panels_wheel_at(float mx, float my, int steps);

/* ---------- shared scroll model (unit-tested on the bench) ------
 *
 * The one scroll idiom for a vertically stacked content area whose
 * total height is known at paint time (the Chat card stack in
 * main.c is the first consumer; the Journal/Activity views inside
 * this module follow the same model with their own state).
 *
 * offset is measured in pixels ABOVE the tail: 0 pins the newest
 * content to the bottom of the viewport (the home position), and
 * larger offsets view older content. total is the content height
 * seen at the last layout. The model gives the three properties
 * the Chat defect demanded:
 *   - the scroll range always covers the full measured content
 *     height, at any viewport height (any window size, any DPI);
 *   - new content follows the tail only when offset is already 0;
 *   - when content grows (or shrinks) while the user is scrolled
 *     up, panels_scroll_set_total shifts offset by the same delta,
 *     so the content on screen does not move.
 * All functions clamp offset into [0, panels_scroll_max]. */
typedef struct {
    float offset; /* px scrolled up from the tail; 0 = at bottom */
    float total;  /* content height at the last layout */
} PanelsScroll;

void panels_scroll_init(PanelsScroll *s);
/* The largest useful offset: max(0, total - view_h). */
float panels_scroll_max(float total, float view_h);
int panels_scroll_at_bottom(const PanelsScroll *s);
/* Record a newly measured content height, applying the
 * stationary-view adjustment when scrolled up. Does not clamp;
 * call panels_scroll_clamp with the current view height after. */
void panels_scroll_set_total(PanelsScroll *s, float new_total);
float panels_scroll_clamp(PanelsScroll *s, float view_h);
/* Move by delta px (positive = toward older content). */
void panels_scroll_by(PanelsScroll *s, float delta, float view_h);
/* Mouse wheel: steps in wheel notches, fractional allowed;
 * positive steps (wheel up) move toward older content, at the
 * module's established 54 px per notch. */
void panels_scroll_wheel_steps(PanelsScroll *s, float steps,
                               float view_h);
/* Page move: dir > 0 toward older content, dir < 0 toward newer,
 * by one viewport height less a small overlap. */
void panels_scroll_page(PanelsScroll *s, int dir, float view_h);
void panels_scroll_to_bottom(PanelsScroll *s);
void panels_scroll_to_top(PanelsScroll *s, float view_h);
/* Scrollbar geometry for a track at (track_y, track_h): the thumb
 * that represents (view_h of total), positioned so offset = max
 * puts it at the track top and offset = 0 at the track bottom.
 * When the content fits, the thumb fills the track. */
void panels_scroll_thumb(const PanelsScroll *s, float view_h,
                         float track_y, float track_h,
                         float *out_y, float *out_h);
/* Inverse of panels_scroll_thumb: the offset a drag to thumb top
 * thumb_y means. Clamped into range. */
float panels_scroll_offset_for_thumb_y(const PanelsScroll *s,
                                       float view_h, float track_y,
                                       float track_h, float thumb_y);
/* The draw shift for a TOP-anchored list scrolled with this
 * model (the rail's TOOLS list): the list's rows are drawn at
 * their natural top minus this shift. offset = max is the
 * list's home (shift 0, first row at the top); offset = 0 shows
 * the tail. The thumb geometry above needs no translation: it
 * sits at the track top exactly when the shift is 0. */
float panels_scroll_top_shift(const PanelsScroll *s, float view_h);
/* 1 when a row at [row_y, row_y + row_h] intersects the viewport
 * [view_top, view_top + view_h]: only a visible row may keep a
 * live click rect. */
int panels_scroll_row_visible(float row_y, float row_h,
                              float view_top, float view_h);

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

/* ---------- Tasks view: the task log (task.jsonl) ---------- */

/* One task, folded from its event log the way the server folds
 * it: the last state wins, attachments are counted, the brief
 * and driver come from the created event. brief is truncated
 * for display. */
typedef struct {
    char code[16];    /* "T-0001" */
    char state[16];   /* open / working / answered / closed */
    char driver[64];  /* driver label from creation, "" if none */
    char brief[160];
    char updated[32]; /* ts of the newest event */
    int attachments;
} PanelsTaskSummary;

/* One displayable thread event. kind is the log's event name
 * (created / message / state / attachment / note); for a
 * message, label is who wrote it (a follow-up from the app
 * carries the origin; a driver's answer carries the driver's
 * label). text is truncated for display; the full text lives
 * in the file and through task_get. */
typedef struct {
    char ts[32];
    char kind[16];
    char label[64];
    char text[1024];
} PanelsTaskEvent;

/* Parse one task.jsonl line into *out. Returns 1 when the line
 * is a JSON object carrying an event field, else 0 (a torn
 * final line from a crash mid-append is simply not an event). */
int panels_task_parse_line(const char *line, PanelsTaskEvent *out);

/* Fold a whole task.jsonl into *out; code is the task's
 * directory name, supplied by the caller. Returns 1 when the
 * file held at least a created event, else 0. */
int panels_task_summarize_file(const char *path, const char *code,
                               PanelsTaskSummary *out);

/* Load up to max thread events from a task.jsonl, oldest first.
 * Returns the count loaded. */
int panels_task_load_file(const char *path, PanelsTaskEvent *out,
                          int max);

#endif /* MUSE_TETHER_PANELS_H */
