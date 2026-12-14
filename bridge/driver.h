/* driver.h - Leg D: the session driver (docs/CHAT-SPAN.md
 * section 5.4). A port of app/agent.h's semantics to the bench,
 * by specification: oneshot spawns per turn and completes at
 * exit; session keeps one process per session_id, ends a turn at
 * the marker line or driver_idle_ms of quiet, respawns with
 * journal replay after a death; stop kills only the in-flight
 * process. An empty seat is reported, never simulated. */
#ifndef TETHER_BRIDGE_DRIVER_H
#define TETHER_BRIDGE_DRIVER_H

#include "config.h"

/* Turn outcome states, mirroring chat/done's state values. */
enum {
    DRV_OK = 0,
    DRV_ERROR = 1,        /* non-zero exit, spawn failure, protocol error */
    DRV_STOPPED = 2,      /* chat/stop ended the turn */
    DRV_DRIVER_GONE = 3,  /* session process exited mid-turn */
    DRV_EMPTY = 4,        /* no driver configured */
    DRV_PEER_GONE = 5,    /* Leg B dropped mid-turn (journaled aborted-by-peer) */
    DRV_FAILING = 6       /* session marked driver_failing (section 5.7) */
};

typedef struct DriverHooks {
    void *ctx;
    /* Reply text fragment from the driver (already class-decoded). */
    void (*on_chunk)(void *ctx, const char *text);
    /* Activity line: kind is "stderr" or "note". */
    void (*on_activity)(void *ctx, const char *kind, const char *text);
    /* A btp tool_call from the driver. The hook relays it and
     * fills *result_text (malloc'd) and *result_is_error; the
     * driver module hands it back to the driver process. For
     * class mcp this never fires (the shim path is used instead);
     * for class plain it never fires (stdout is never parsed). */
    void (*on_tool_call)(void *ctx, const char *call_id, const char *tool,
                         const char *args_json, char **result_text, int *result_is_error);
    /* Periodic service while a turn runs: returns 0 normally,
     * 1 when a stop was requested for this turn, 2 when Leg B was
     * lost. The hook also services the Leg E rendezvous. */
    int (*periodic)(void *ctx);
} DriverHooks;

typedef struct {
    const char *session_id;
    const char *turn_id;
    const char *message;        /* the new user message */
    const char *assembled;      /* seed+transcript+message (oneshot, first, respawn) */
    const char *images_json;    /* the turn's images array JSON, or NULL */
    char **image_paths;         /* inbox paths for plain carriage */
    int image_count;
    int is_new_session;         /* no conversation journal existed at turn start */
    int respawn_with_replay;    /* filled by driver_run_turn when a dead session process was replaced */
} DriverTurn;

typedef struct {
    int state;              /* DRV_* */
    int exit_code;          /* process exit code; -1 when it could not start */
    char *text;             /* malloc'd full reply text (partial on stop/error) */
    char images_delivered[16]; /* none | args | stdin | blocks */
    char error[512];        /* plain language when state is not DRV_OK */
} DriverResult;

int driver_is_configured(const BridgeConfig *cfg);
/* 1 when a live session process exists for session_id. */
int driver_session_alive(const char *session_id);
/* Run one turn to completion. Blocking, with the hooks called as
 * events arrive. */
DriverResult driver_run_turn(const BridgeConfig *cfg, const DriverTurn *turn,
                             const DriverHooks *hooks);
/* Kill the in-flight driver process (stop semantics). */
void driver_kill_current(void);
/* Reap session processes idle longer than the config allows and
 * clear expired driver_failing marks. Called from the main loop. */
void driver_reap_idle(const BridgeConfig *cfg);
/* Kill every session process (bridge shutdown). */
void driver_shutdown_all(void);

#endif
