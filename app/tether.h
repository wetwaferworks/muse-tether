/* tether.h - the app side of the Muse Tether wire.
 *
 * The app spawns tether-server.exe (expected beside the app
 * executable) as a child process and speaks newline-delimited
 * JSON-RPC to it over anonymous pipes: the same MCP-over-stdio
 * protocol the server's smoke test proves. All calls are
 * asynchronous: results come back to the main window as messages,
 * so the window never freezes on a slow tool call.
 *
 * Messages posted to the notify window:
 *   WM_TETHER_CONNECTED  lParam = TetherInfo* (heap; free with free())
 *   WM_TETHER_RESULT     lParam = TetherCallResult* (heap; free the
 *                        struct and its text with free())
 *   WM_TETHER_GONE       wParam = generation (the server exited
 *                        while connected)
 * Results carry the connection generation so the window can drop
 * answers from a connection the user has already closed.
 */
#ifndef MUSE_TETHER_CLIENT_H
#define MUSE_TETHER_CLIENT_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define WM_TETHER_CONNECTED (WM_APP + 1)
#define WM_TETHER_RESULT (WM_APP + 2)
#define WM_TETHER_GONE (WM_APP + 3)

/* The server's served tool list is the cap this client must
 * hold: 30 tools at Phase 4 (14 base, 5 transfer, 6 input, 5
 * browser; counted from the tools/list fragments). It was 16
 * until workstation-readiness Defect 3: at 16 the rail silently
 * dropped every tool past the sixteenth, at any window height.
 * 32 matches the bridge's MCP_MAX_TOOLS and leaves headroom. */
#define TETHER_MAX_TOOLS 32
#define TETHER_TOOL_NAME_MAX 64

typedef struct {
    int ok; /* 1 when the handshake and tool list completed */
    unsigned generation;
    char error[512]; /* plain-language failure when ok == 0 */
    char server_name[128];
    char server_version[64];
    int tool_count;
    char tools[TETHER_MAX_TOOLS][TETHER_TOOL_NAME_MAX];
} TetherInfo;

typedef struct {
    unsigned generation;
    char tool[TETHER_TOOL_NAME_MAX];
    int is_error;
    char *text; /* heap; the tool's text, or a plain-language failure */
} TetherCallResult;

/* Begin connecting in the background. Returns the new connection
 * generation (nonzero), or 0 when the attempt could not even start.
 * The outcome arrives as WM_TETHER_CONNECTED either way. */
unsigned tether_start(HWND notify);

/* Stop the server and tear the connection down. Safe to call when
 * not connected. Bumps the generation, so in-flight results from
 * the old connection are ignored by the window. */
void tether_disconnect(void);

/* Run one tool with a raw JSON object as its arguments (for example
 * "{}" or "{\"lines\":50}"). Returns 0 when the call is in flight,
 * -1 when not connected or another call is already running. The
 * result arrives as WM_TETHER_RESULT. */
int tether_call(const char *tool, const char *args_json);

/* Convenience wrappers that build the arguments object with proper
 * JSON escaping. Same return contract as tether_call. */
int tether_call_shell(const char *command_utf8);
int tether_call_repo_status(const char *path_utf8);

#endif /* MUSE_TETHER_CLIENT_H */
