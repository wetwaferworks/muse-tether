/* remote.h - the Phase 3 remote transport (docs/CHAT-SPAN.md
 * section 4): the same window-message contract as app/agent.h,
 * with the conversation's other end on the bench, reached through
 * tether-chatd (Leg A, stdio pipes) and the bridge (Leg B).
 *
 * The module mirrors agent.h one-for-one so main.c's wiring is a
 * transport selection, not a second conversation layer:
 *   remote_is_configured, remote_not_configured_text,
 *   remote_start (agent_start's signature, images included),
 *   remote_stop, remote_is_running, remote_shutdown.
 * Return codes reuse agent.h's (AGENT_OK / AGENT_BUSY /
 * AGENT_NOT_CONFIGURED / AGENT_BAD_ARGS); two remote-only
 * negatives are added below. Payload ownership is agent.h's:
 * every WM_AGENT_* lParam is heap and freed exactly once by the
 * window (free()).
 *
 * Two entry points are additions the coordinator's wiring needs
 * and section 4.1 does not name: remote_connect() starts chatd
 * and requests a status snapshot without a turn (so the status
 * progression and the Settings live status line exist before the
 * first send), and remote_status_info() exposes the section 4.4
 * status enum for the window and the Settings surface.
 *
 * The chat pairing token is never a config key and never enters
 * this module's value space: remote.c learns only whether
 * <data dir>/chat-token.txt is set (presence), via the same
 * data-directory resolution chatd uses (server/core.h's
 * tether_data_dir).
 *
 * Factoring (the transport-free seam, chatd.c's house precedent):
 * the chat/1 protocol core - frame parsing, the chat/done to
 * MtAgentDone mapping, chunk line splitting, the status machine,
 * the send gate, generation discipline, chatd-death accounting -
 * is platform-neutral C in the first half of remote.c and is
 * declared unconditionally below (RemoteCore and friends), so a
 * native bench harness (tests/test_remote.c) drives it against a
 * recording sink with no Win32 present. The Win32 supervision
 * (chatd pipes, one worker thread, window messages) is the second
 * half of remote.c, compiled only under _WIN32, and is a thin
 * sink over the core. On a native build remote.c compiles the
 * core only.
 */
#ifndef MUSE_TETHER_REMOTE_H
#define MUSE_TETHER_REMOTE_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include "agent.h" /* WM_AGENT_*, MtAgentDone, AGENT_* */
/* Coordinator addition (Phase 3 integration): a tool result's
 * image (CHAT-SPAN 3.6) is delivered as its own payload, since
 * the section 4.1 contract's four messages have no room for
 * image bytes. lParam = RemoteImage* (heap; see below). */
#define WM_AGENT_IMAGE (WM_APP + 24)
#else
/* Native bench build: the same contract, without windows.h.
 * The values and the struct layout match agent.h exactly. */
#define WM_AGENT_LINE 0x8014     /* WM_APP (0x8000) + 20 */
#define WM_AGENT_ACTIVITY 0x8015 /* WM_APP + 21 */
#define WM_AGENT_DONE 0x8016     /* WM_APP + 22 */
#define WM_AGENT_GONE 0x8017     /* WM_APP + 23 */
#define WM_AGENT_IMAGE 0x8018    /* WM_APP + 24 */
#define AGENT_OK 0
#define AGENT_BUSY (-1)
#define AGENT_NOT_CONFIGURED (-2)
#define AGENT_BAD_ARGS (-3)
#define AGENT_IMAGES_NONE 0
#define AGENT_IMAGES_ARGS 1
#define AGENT_IMAGES_STDIN 2
typedef struct {
    int exit_code;
    int stopped;
    int spawn_failed;
    int images_delivered;
    char *text;
    char error[512];
} MtAgentDone;
#endif

#define REMOTE_UNREACHABLE (-4)   /* chatd up, bridge absent at send
                                   * time after the connect grace */
#define REMOTE_AUTH_REFUSED (-5)  /* last Leg B outcome was an auth
                                   * refusal */

/* The connect grace of section 4.4 state 3, in milliseconds. */
#define REMOTE_CONNECT_GRACE_MS 10000u

/* ---------- the honest statuses (section 4.4) ---------- */

/* The eight normative states, plus REMOTE_STATUS_CONNECTING for
 * the inside of the connect grace (the window shows it while the
 * grace runs; after the grace the same facts read UNREACHABLE). */
typedef enum {
    REMOTE_STATUS_NOT_CONFIGURED = 0, /* 4.4.1 */
    REMOTE_STATUS_RENDEZVOUS_DOWN,    /* 4.4.2 */
    REMOTE_STATUS_CONNECTING,         /* grace window of 4.4.3 */
    REMOTE_STATUS_UNREACHABLE,        /* 4.4.3 */
    REMOTE_STATUS_AUTH_REFUSED,       /* 4.4.4 */
    REMOTE_STATUS_TARGET_MISMATCH,    /* 4.4.5 */
    REMOTE_STATUS_DRIVER_EMPTY,       /* 4.4.6 */
    REMOTE_STATUS_TOOLS_DOWN,         /* 4.4.7 */
    REMOTE_STATUS_READY               /* 4.4.8 */
} RemoteStatus;

typedef struct {
    RemoteStatus status;
    char bridge[24];        /* waiting|connected|auth_refused|gone|"" */
    char endpoint_id[128];  /* from chat/status or chat/hello */
    char target[128];       /* the configured remote_target */
    int driver_configured;
    char driver_mode[32];   /* from the bridge's chat/hello, relayed
                             * by chatd inside chat/status (coordinator
                             * integration completed that relay) */
    char driver_class[32];  /* same provenance as driver_mode */
    char tools_leg[16];     /* up|down|auth|"" */
    int tools_count;        /* from chat/hello when seen, else -1 */
    char detail[256];       /* chatd's plain detail, no secrets */
    int chatd_deaths;       /* chatd exits in this app run */
    /* The exact wire word of the last turn's images_delivered
     * ("none"|"args"|"stdin"|"blocks"), for the session file's
     * tool turn (section 4.1): MtAgentDone carries only the enum,
     * which maps "blocks" to AGENT_IMAGES_ARGS. */
    char last_images_word[16];
    int last_done_truncated; /* last chat/done carried truncated:true */
} RemoteStatusInfo;

/* The normative status card text for a state, in the established
 * voice (section 4.4, in spirit). Uses info's fields where the
 * text names them. */
void remote_status_text(RemoteStatus status,
                        const RemoteStatusInfo *info,
                        char *out, size_t out_len);

/* ---------- the transport-free protocol core ---------- */

/* Sink over the core. Ownership mirrors the window messages:
 * line/activity/done payloads are heap and ownership transfers
 * to the sink (free with free(); a done's text first, then the
 * struct). gone carries no payload. gen is the generation the
 * payload belongs to; the core never calls the sink for a stale
 * generation. Any callback may be NULL. */
/* A tool result's image, saved by the core to a temp file in
 * the image inbox (below) and handed over for the window to
 * move beside the session. Heap: free name and temp_path with
 * free(), then the struct. */
typedef struct {
    char *name;      /* the frame's image name, e.g. capture_screen.png */
    char *temp_path; /* the saved temp file (full path) */
} RemoteImage;

typedef struct {
    void *ctx;
    void (*line)(void *ctx, char *heap_line, unsigned gen);
    void (*activity)(void *ctx, char *heap_line, unsigned gen);
    void (*done)(void *ctx, MtAgentDone *heap_done, unsigned gen);
    void (*gone)(void *ctx, int exit_code, unsigned gen);
    /* May be NULL: then tool-result images are announced as an
     * activity line only and their bytes are not saved. */
    void (*image)(void *ctx, RemoteImage *heap_image, unsigned gen);
} RemoteSink;

/* Chunk line splitter (section 4.1): a chat/chunk's text is split
 * into lines; a trailing partial line is held until its newline
 * or the turn's end, and a chunk boundary inside a multi-byte
 * UTF-8 sequence holds the sequence's bytes until the rest
 * arrives, so no line is ever split mid-character. */
typedef struct {
    char *buf;      /* held partial line (bytes, not NUL-counted) */
    size_t len, cap;
    char hold[4];   /* held incomplete UTF-8 tail bytes */
    size_t hold_len;
} RemoteSplitter;

typedef struct {
    unsigned generation;    /* bumped on every start/stop */
    int configured;         /* remote.c sets from config + token
                             * presence; the core only reads it */
    int running;            /* a turn is in flight */
    int stopped;            /* remote stop requested for this turn */
    int refuse_sends;       /* second chatd death: section 4.3 */
    int chatd_up;           /* the Win32 layer's Leg A state */
    int ack_driver_empty;   /* this turn's ack said driver:"empty" */
    uint64_t transport_started_ms;
    uint64_t waiting_since_ms; /* last entry into waiting/gone */
    RemoteStatusInfo info;  /* bridge-side facts (status is derived) */
    char image_inbox[512];  /* directory the core saves tool-result
                             * images into ("" = do not save) */
    RemoteSplitter splitter;
    char *accum;            /* this turn's streamed reply lines */
    size_t accum_len, accum_cap;
    char turn_id[64];
    char session_id[64];
    int turn_images_delivered; /* enum for the in-flight turn */
} RemoteCore;

void remote_core_init(RemoteCore *core);
void remote_core_destroy(RemoteCore *core);
/* Set the directory tool-result images are saved into (the
 * transport sets the data directory; "" disables saving). */
void remote_core_set_image_inbox(RemoteCore *core, const char *dir);
/* Set the expected endpoint_id (remote_target). */
void remote_core_set_target(RemoteCore *core, const char *target);
/* Record that the transport (chatd) started at now_ms; resets the
 * waiting clock used by the connect grace. */
void remote_core_note_transport_start(RemoteCore *core,
                                      uint64_t now_ms);
/* Bump the generation (every transport start/stop). In-flight
 * state is dropped; frames and completions stamped with an older
 * generation are discarded by remote_core_handle_frame. Returns
 * the new generation. */
unsigned remote_core_bump_generation(RemoteCore *core);
/* The effective status at now_ms (the grace is applied here). */
RemoteStatus remote_core_status(const RemoteCore *core,
                                uint64_t now_ms);
/* Fill out with the effective status and the current facts. */
void remote_core_status_info(const RemoteCore *core, uint64_t now_ms,
                             RemoteStatusInfo *out);
/* The send gate, shared by remote_start and the bench harness:
 * AGENT_OK, AGENT_NOT_CONFIGURED, AGENT_BUSY,
 * REMOTE_UNREACHABLE, or REMOTE_AUTH_REFUSED. DRIVER_EMPTY and
 * TOOLS_DOWN do not refuse sends (section 4.4 states 6 and 7). */
int remote_core_check_send(const RemoteCore *core, uint64_t now_ms);
/* Begin a turn in the core and build its chat/turn frame.
 * images_array_json is a complete JSON array text ("[...]" ) or
 * NULL for no images; the Win32 layer builds it (base64, caps of
 * section 3.6). On AGENT_OK *frame_out is a heap chat/turn line
 * (no newline; caller frees and writes it to Leg A). */
int remote_core_begin_turn(RemoteCore *core, const char *turn_id,
                           const char *session_id,
                           const char *text,
                           const char *images_array_json,
                           char **frame_out);
/* Build the chat/stop frame for the in-flight turn (heap, caller
 * frees), or NULL when no turn is in flight. Marks the turn
 * stopped; the bridge's chat/done completes it. */
char *remote_core_build_stop_frame(RemoteCore *core);
/* Build the Leg A opening frames (heap, caller frees). */
char *remote_core_build_config_frame(int chat_port,
                                     const char *remote_host);
char *remote_core_build_hello_frame(void);
/* Handle one frame line from chatd (Leg A). Returns 1 when the
 * frame was consumed for the current generation, 0 when it was
 * dropped as stale or unparseable. chat/status updates the status
 * machine; a bridge:gone status during a turn closes the turn
 * with the app's own error note (section 3.7); chat/chunk,
 * chat/activity, chat/tool_call, chat/tool_result and chat/done
 * become sink calls with agent.h ownership. */
int remote_core_handle_frame(RemoteCore *core, const char *line,
                             unsigned gen, const RemoteSink *sink,
                             uint64_t now_ms);
/* chatd exited (Leg A EOF / process exit). Between turns this is
 * a gone call; during a turn it completes the turn with
 * spawn_failed semantics and the section 4.3 error text. The
 * second death in one run sets refuse_sends and the
 * RENDEZVOUS_DOWN status. */
void remote_core_chatd_exited(RemoteCore *core, int exit_code,
                              const RemoteSink *sink, unsigned gen);
/* The chat/done to MtAgentDone mapping alone (section 4.1), for
 * tests: on a chat/done line, *out is a heap MtAgentDone (text
 * heap; free both), the exact wire images word is copied to
 * images_word_out, and *truncated_out is set. ack_empty is the
 * turn's ack state (driver:"empty" maps to spawn_failed).
 * Returns 1 when the line was a chat/done, 0 otherwise. */
int remote_done_from_frame(const char *line, int ack_empty,
                           MtAgentDone **out,
                           char *images_word_out,
                           size_t images_word_len,
                           int *truncated_out);
/* Map a wire images_delivered word to agent.h's enum:
 * none->NONE, args->ARGS, stdin->STDIN, blocks->ARGS (section
 * 4.1: the closest truthful existing value; the exact word is
 * preserved by the caller in the session file's tool turn). */
int remote_images_enum(const char *word);
/* Feed one chunk's text through a splitter, emitting each
 * complete line through emit (borrowed line, valid only during
 * the call). remote_splitter_flush emits a held trailing partial
 * line at the turn's end. */
typedef void (*RemoteLineFn)(void *ctx, const char *line);
void remote_splitter_feed(RemoteSplitter *sp, const char *text,
                          size_t text_len, RemoteLineFn emit,
                          void *ctx);
void remote_splitter_flush(RemoteSplitter *sp, RemoteLineFn emit,
                           void *ctx);
void remote_splitter_reset(RemoteSplitter *sp);
void remote_splitter_destroy(RemoteSplitter *sp);

#ifdef _WIN32
/* ---------- the Win32 transport (agent.h's mirror) ---------- */

/* 1 when the remote transport is configured: remote_target is
 * non-empty and a chat pairing token is set (presence only; the
 * value never enters this module). */
int remote_is_configured(void);

/* The honest status card text for the current state (section
 * 4.4), naming the remedy, into out. Despite the name (kept for
 * the agent.h mirror) this renders every refusal state, extended
 * per section 4.1: not-configured, rendezvous down, unreachable,
 * auth refused, target mismatch. */
void remote_not_configured_text(char *out, size_t out_len);

/* Start chatd if needed and request a status snapshot, without a
 * turn. Returns the transport generation (nonzero), or 0 when
 * chatd could not even be spawned (the RENDEZVOUS_DOWN status
 * then carries the reason). Safe to call when already started:
 * it re-requests a snapshot. */
unsigned remote_connect(HWND notify);

/* Start one turn. Same signature and message contract as
 * agent_start. The session_id is read from active_session
 * through app/config.h (agent_start has no session parameter;
 * see the integration note). Returns AGENT_OK when the turn is
 * in flight, otherwise AGENT_* / REMOTE_* and no turn messages
 * are posted (a spawn failure of chatd mid-start still completes
 * through WM_AGENT_DONE with spawn_failed, exactly as agent.c
 * does for its process). */
int remote_start(HWND notify, const char *message_utf8,
                 const char *const *image_paths, int image_count);

/* Send chat/stop for the in-flight turn; the bridge completes it
 * with state stopped and the partial text. Safe when idle. */
void remote_stop(void);

/* 1 while a turn is in flight. */
int remote_is_running(void);

/* Kill chatd and release the module's state, without posting
 * further messages. Call at window shutdown. */
void remote_shutdown(void);

/* The current status for the window and the Settings live status
 * line. */
RemoteStatus remote_status(void);
void remote_get_status_info(RemoteStatusInfo *out);

/* The current transport generation. WM_AGENT_GONE from this
 * module carries it in lParam (agent.c's carries 0); the window
 * drops a GONE whose lParam is neither 0 nor this value. */
unsigned remote_generation(void);
#endif /* _WIN32 */

#endif /* MUSE_TETHER_REMOTE_H */
