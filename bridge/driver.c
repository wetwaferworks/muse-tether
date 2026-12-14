#define _POSIX_C_SOURCE 200809L
/* driver.c - see driver.h. POSIX process plumbing: fork/exec,
 * pipes, poll. Only processes this module spawned for a turn or a
 * session are ever signaled. */
#include "driver.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../server/json.h"
#include "journal.h"
#include "toolproto.h"

#define MAX_SESSIONS 16
#define MAX_ARGS 32

typedef struct {
    char session_id[128];
    pid_t pid;
    int in_fd, out_fd, err_fd;
    LineReader out_lr, err_lr;
    long last_used_ms;
    int crash_times[8]; /* seconds (monotonic/1000) ring */
    int crash_count;
    long failing_until_ms; /* 0 = not failing */
} SessProc;

static SessProc g_sessions[MAX_SESSIONS];
static pid_t g_current_pid = -1; /* in-flight process for stop */

int driver_is_configured(const BridgeConfig *cfg) {
    return cfg->driver_command[0] != '\0';
}

static SessProc *find_session(const char *session_id, int create) {
    SessProc *empty = NULL;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (g_sessions[i].session_id[0] && strcmp(g_sessions[i].session_id, session_id) == 0)
            return &g_sessions[i];
        if (!g_sessions[i].session_id[0] && !empty) empty = &g_sessions[i];
    }
    if (create && empty) {
        memset(empty, 0, sizeof *empty);
        snprintf(empty->session_id, sizeof empty->session_id, "%s", session_id);
        empty->pid = -1;
        empty->in_fd = empty->out_fd = empty->err_fd = -1;
        lr_init(&empty->out_lr, -1);
        lr_init(&empty->err_lr, -1);
        return empty;
    }
    return NULL;
}

int driver_session_alive(const char *session_id) {
    SessProc *s = find_session(session_id, 0);
    if (!s || s->pid <= 0) return 0;
    int status;
    pid_t r = waitpid(s->pid, &status, WNOHANG);
    if (r == s->pid) { s->pid = -1; return 0; }
    return 1;
}

static void note_crash(SessProc *s) {
    long now_s = tp_now_ms() / 1000;
    s->crash_times[s->crash_count % 8] = (int)now_s;
    s->crash_count++;
    int recent = 0;
    int n = s->crash_count < 8 ? s->crash_count : 8;
    for (int i = 0; i < n; i++) if (now_s - s->crash_times[i] <= 600) recent++;
    if (recent >= 3) {
        s->failing_until_ms = tp_now_ms() + 30L * 60 * 1000;
        bridge_journalf("driver session=%s marked driver_failing (three crashes within ten minutes)",
                        s->session_id);
    }
}

/* Build the argv for a driver spawn. Handles {prompt} (removed,
 * message appended as the final argument), {images} (expanded to
 * --image <path> pairs), and {mcp_config} (the generated shim
 * config path). Returns a malloc'd argv (strings owned by the
 * returned array's companion storage) or NULL. */
typedef struct { char *argv[MAX_ARGS + 2]; char *storage; } ArgvBuilt;

static int build_argv(const BridgeConfig *cfg, const DriverTurn *turn,
                      const char *mcp_config_path, ArgvBuilt *out) {
    memset(out, 0, sizeof *out);
    /* Tokenize driver_args on whitespace (no quoting in v1 config). */
    char copy[1024];
    snprintf(copy, sizeof copy, "%s", cfg->driver_args);
    char *tokens[64];
    int ntok = 0;
    char *save = NULL;
    for (char *t = strtok_r(copy, " \t", &save); t && ntok < 64; t = strtok_r(NULL, " \t", &save))
        tokens[ntok++] = t;
    StrBuf store;
    sb_init(&store);
    int argc = 0;
    out->argv[argc++] = (char *)cfg->driver_command;
    int has_prompt = 0;
    for (int i = 0; i < ntok && argc < MAX_ARGS; i++) {
        if (strcmp(tokens[i], "{prompt}") == 0) { has_prompt = 1; continue; }
        if (strcmp(tokens[i], "{images}") == 0) {
            for (int k = 0; k < turn->image_count && argc + 1 < MAX_ARGS; k++) {
                out->argv[argc++] = "--image";
                out->argv[argc++] = turn->image_paths[k];
            }
            continue;
        }
        if (strcmp(tokens[i], "{mcp_config}") == 0) {
            out->argv[argc++] = (char *)(mcp_config_path ? mcp_config_path : "");
            continue;
        }
        out->argv[argc++] = tokens[i];
    }
    if (has_prompt) {
        /* The message goes as the final argument; keep a copy in
         * storage because `copy` dies with this frame's caller
         * copy... tokens point into `copy`, so duplicate all. */
        (void)store;
    }
    /* Duplicate every token string (they point into the local copy). */
    StrBuf dup;
    sb_init(&dup);
    size_t offs[MAX_ARGS + 2];
    for (int i = 1; i < argc; i++) {
        offs[i] = dup.len;
        sb_puts(&dup, out->argv[i]);
        sb_putc(&dup, '\0');
    }
    if (has_prompt && argc < MAX_ARGS + 1) {
        offs[argc] = dup.len;
        sb_puts(&dup, turn->message ? turn->message : "");
        sb_putc(&dup, '\0');
        argc++;
    }
    out->storage = dup.buf;
    for (int i = 1; i < argc; i++) out->argv[i] = out->storage + offs[i];
    out->argv[argc] = NULL;
    sb_free(&store);
    return argc;
}

/* Write the per-session MCP config for class mcp: points the
 * driver at the shim beside the bridge. Returns a malloc'd path
 * or NULL. The format is the generic {"mcpServers":{...}} shape;
 * per-host templates are that host's integration note (5.6). */
static char *write_mcp_config(const BridgeConfig *cfg, const char *session_id) {
    char path[BRIDGE_PATH_MAX];
    snprintf(path, sizeof path, "%.*s/mcp-config-%.*s.json", 800, cfg->data_dir, 128, session_id);
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"mcpServers\":{\"tether\":{\"command\":");
    sb_put_json_string(&sb, cfg->mcp_shim_path);
    sb_puts(&sb, ",\"args\":[]}}}");
    if (sb.buf) fputs(sb.buf, f);
    sb_free(&sb);
    fclose(f);
    return tp_strdup(path);
}

typedef struct {
    pid_t pid;
    int in_fd, out_fd, err_fd;
} Spawned;

static int spawn_driver(const BridgeConfig *cfg, const DriverTurn *turn,
                        const char *mcp_config_path, Spawned *sp, char *err, size_t err_len) {
    ArgvBuilt ab;
    if (build_argv(cfg, turn, mcp_config_path, &ab) <= 0) {
        snprintf(err, err_len, "could not build the driver command line");
        return 0;
    }
    int inpipe[2], outpipe[2], errpipe[2];
    if (pipe(inpipe) || pipe(outpipe) || pipe(errpipe)) {
        snprintf(err, err_len, "could not create driver pipes");
        free(ab.storage);
        return 0;
    }
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(err, err_len, "could not fork the driver process");
        free(ab.storage);
        return 0;
    }
    if (pid == 0) {
        dup2(inpipe[0], STDIN_FILENO);
        dup2(outpipe[1], STDOUT_FILENO);
        dup2(errpipe[1], STDERR_FILENO);
        close(inpipe[0]); close(inpipe[1]);
        close(outpipe[0]); close(outpipe[1]);
        close(errpipe[0]); close(errpipe[1]);
        execv(cfg->driver_command, ab.argv);
        _exit(127);
    }
    close(inpipe[0]); close(outpipe[1]); close(errpipe[1]);
    sp->pid = pid;
    sp->in_fd = inpipe[1];
    sp->out_fd = outpipe[0];
    sp->err_fd = errpipe[0];
    free(ab.storage);
    bridge_journalf("driver spawn pid=%ld command=%s mode=%s class=%s session=%s",
                    (long)pid, cfg->driver_command, cfg->driver_mode, cfg->driver_class,
                    turn->session_id);
    return 1;
}

static void write_all_fd(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) { if (errno == EINTR) continue; break; }
        off += (size_t)n;
    }
}

static void append_text(StrBuf *sb, const char *text) { if (text) sb_puts(sb, text); }

/* ---- the shared turn pump ------------------------------------ */

typedef struct {
    const BridgeConfig *cfg;
    const DriverHooks *hooks;
    StrBuf full;         /* assembled reply text */
    int protocol_error;  /* a malformed btp line was seen */
    int final_seen;
    int final_exit;
    int stop_state;      /* 0 none, 1 stop, 2 peer gone */
    long last_data_ms;
} Pump;

/* Handle one btp line from the driver. Returns 1 when the turn is
 * complete (final seen). */
static int pump_btp_line(Pump *p, const char *line, int driver_in_fd) {
    char err[64];
    Json *j = json_parse(line, err, sizeof err);
    if (!j) {
        p->protocol_error = 1;
        if (p->hooks->on_activity)
            p->hooks->on_activity(p->hooks->ctx, "note", "driver protocol error: a line was not valid Bridge Tool Protocol JSON");
        bridge_journalf("driver protocol error: malformed btp line (length %zu)", strlen(line));
        return 0;
    }
    const char *type = json_get_string(j, "type", "");
    if (strcmp(type, "reply") == 0) {
        const char *text = json_get_string(j, "text", "");
        append_text(&p->full, text);
        if (p->hooks->on_chunk) p->hooks->on_chunk(p->hooks->ctx, text);
    } else if (strcmp(type, "activity") == 0) {
        if (p->hooks->on_activity)
            p->hooks->on_activity(p->hooks->ctx, "note", json_get_string(j, "text", ""));
    } else if (strcmp(type, "tool_call") == 0) {
        const char *call_id = json_get_string(j, "call_id", "t?");
        const char *tool = json_get_string(j, "tool", "");
        const Json *args = json_get(j, "arguments");
        char *args_json = tp_json_serialize(args);
        char *result_text = NULL;
        int result_is_error = 1;
        if (p->hooks->on_tool_call)
            p->hooks->on_tool_call(p->hooks->ctx, call_id, tool, args_json,
                                   &result_text, &result_is_error);
        StrBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "{\"type\":\"tool_result\",\"call_id\":");
        sb_put_json_string(&sb, call_id);
        sb_printf(&sb, ",\"is_error\":%s,\"text\":", result_is_error ? "true" : "false");
        sb_put_json_string(&sb, result_text ? result_text : "");
        sb_putc(&sb, '}');
        if (sb.buf) { write_all_fd(driver_in_fd, sb.buf, sb.len); write_all_fd(driver_in_fd, "\n", 1); }
        sb_free(&sb);
        free(args_json);
        free(result_text);
        json_free(j);
        return 0;
    } else if (strcmp(type, "final") == 0) {
        p->final_seen = 1;
        p->final_exit = (int)json_get_number(j, "exit_code", 0);
        json_free(j);
        return 1;
    } else {
        p->protocol_error = 1;
        if (p->hooks->on_activity)
            p->hooks->on_activity(p->hooks->ctx, "note", "driver protocol error: unknown Bridge Tool Protocol frame type");
        bridge_journalf("driver protocol error: unknown btp type '%s'", type);
    }
    json_free(j);
    return 0;
}

/* Pump a process's stdout/stderr until the turn ends.
 * mode_btp: stdout is NDJSON. plain: stdout is reply text.
 * session_plain: end at marker line or idle.
 * Ends on: EOF of stdout, final (btp), marker/idle (session plain),
 * process exit (oneshot), stop/peer from periodic.
 * Returns: 0 = ended by EOF/exit, 1 = ended cleanly (final/marker/idle),
 * 2 = stopped, 3 = peer gone. *exit_code gets the process code when
 * the process was reaped here (oneshot always; session when it died). */
static int pump_turn(Pump *p, int in_fd, LineReader *out_lr, LineReader *err_lr,
                     int mode_btp, int session_plain, const char *marker,
                     int idle_ms, pid_t pid, int *exit_code, int *reaped) {
    *reaped = 0;
    *exit_code = 0;
    p->last_data_ms = tp_now_ms();
    char out_piece[65536];
    size_t out_used = 0; /* partial plain-stdout / btp line assembly */
    for (;;) {
        if (p->hooks->periodic) {
            int s = p->hooks->periodic(p->hooks->ctx);
            if (s != 0) {
                if (pid > 0) kill(pid, SIGKILL);
                return s == 1 ? 2 : 3;
            }
        }
        struct pollfd pf[2];
        pf[0].fd = out_lr->fd; pf[0].events = POLLIN; pf[0].revents = 0;
        pf[1].fd = err_lr->fd; pf[1].events = POLLIN; pf[1].revents = 0;
        int timeout = 50;
        if (session_plain) {
            long idle_for = tp_now_ms() - p->last_data_ms;
            if (idle_for >= idle_ms && out_used == 0) return 1;
        }
        int r = poll(pf, 2, timeout);
        if (r < 0 && errno != EINTR) return 0;
        if (r > 0 && (pf[1].revents & (POLLIN | POLLHUP))) {
            /* stderr: line-buffered activity */
            char buf[4096];
            ssize_t n = read(err_lr->fd, buf, sizeof buf - 1);
            if (n > 0) {
                buf[n] = '\0';
                char *save = NULL;
                for (char *ln = strtok_r(buf, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
                    size_t L = strlen(ln);
                    if (L && ln[L-1] == '\r') ln[L-1] = '\0';
                    if (p->hooks->on_activity) p->hooks->on_activity(p->hooks->ctx, "stderr", ln);
                }
            }
        }
        if (r > 0 && (pf[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[8192];
            ssize_t n = read(out_lr->fd, buf, sizeof buf);
            if (n == 0) {
                /* EOF: flush any partial piece, then the turn is over. */
                if (out_used) {
                    out_piece[out_used] = '\0';
                    if (mode_btp) { if (pump_btp_line(p, out_piece, in_fd)) return 1; }
                    else { append_text(&p->full, out_piece); if (p->hooks->on_chunk) p->hooks->on_chunk(p->hooks->ctx, out_piece); }
                }
                return 0;
            }
            if (n < 0) { if (errno != EINTR && errno != EAGAIN) return 0; continue; }
            p->last_data_ms = tp_now_ms();
            if (!mode_btp && !session_plain) {
                /* plain oneshot/mcp: stream raw fragments */
                char *frag = strndup(buf, (size_t)n);
                append_text(&p->full, frag);
                if (p->hooks->on_chunk) p->hooks->on_chunk(p->hooks->ctx, frag);
                free(frag);
                continue;
            }
            /* Line assembly for btp and session-plain. */
            for (ssize_t i = 0; i < n; i++) {
                char c = buf[i];
                if (c == '\n') {
                    out_piece[out_used] = '\0';
                    if (out_used && out_piece[out_used-1] == '\r') out_piece[--out_used] = '\0';
                    if (mode_btp) {
                        if (pump_btp_line(p, out_piece, in_fd)) return 1;
                    } else {
                        if (marker && strcmp(out_piece, marker) == 0) { out_used = 0; return 1; }
                        append_text(&p->full, out_piece);
                        append_text(&p->full, "\n");
                        if (p->hooks->on_chunk) {
                            StrBuf one; sb_init(&one); sb_puts(&one, out_piece); sb_putc(&one, '\n');
                            p->hooks->on_chunk(p->hooks->ctx, one.buf ? one.buf : "");
                            sb_free(&one);
                        }
                    }
                    out_used = 0;
                } else if (out_used + 1 < sizeof out_piece) {
                    out_piece[out_used++] = c;
                }
            }
        }
        /* Session plain idle end is handled at loop top. */
    }
}

static int wait_exit(pid_t pid, int *exit_code) {
    int status = 0;
    pid_t r;
    do { r = waitpid(pid, &status, 0); } while (r < 0 && errno == EINTR);
    if (r != pid) { *exit_code = -1; return 0; }
    if (WIFEXITED(status)) *exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) *exit_code = 128 + WTERMSIG(status);
    else *exit_code = -1;
    return 1;
}

static DriverResult result_new(void) {
    DriverResult r;
    memset(&r, 0, sizeof r);
    r.exit_code = 0;
    snprintf(r.images_delivered, sizeof r.images_delivered, "none");
    return r;
}

/* Build the btp turn frame line for a turn. */
static char *btp_turn_frame(const DriverTurn *turn, const char *text) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"type\":\"turn\",\"turn_id\":");
    sb_put_json_string(&sb, turn->turn_id);
    sb_puts(&sb, ",\"text\":");
    sb_put_json_string(&sb, text ? text : "");
    sb_puts(&sb, ",\"images\":");
    sb_puts(&sb, turn->images_json && *turn->images_json ? turn->images_json : "[]");
    sb_putc(&sb, '}');
    return sb.buf ? sb.buf : tp_strdup("{}");
}

DriverResult driver_run_turn(const BridgeConfig *cfg, const DriverTurn *turn,
                             const DriverHooks *hooks) {
    DriverResult res = result_new();
    int is_btp = strcmp(cfg->driver_class, "btp") == 0;
    int is_mcp = strcmp(cfg->driver_class, "mcp") == 0;
    int is_session = strcmp(cfg->driver_mode, "session") == 0;

    if (turn->image_count > 0) {
        if (is_btp || is_mcp) snprintf(res.images_delivered, sizeof res.images_delivered, "blocks");
        else if (strstr(cfg->driver_args, "{images}")) snprintf(res.images_delivered, sizeof res.images_delivered, "args");
        else snprintf(res.images_delivered, sizeof res.images_delivered, "stdin");
    }

    if (!driver_is_configured(cfg)) {
        res.state = DRV_EMPTY;
        res.exit_code = -1;
        snprintf(res.error, sizeof res.error,
                 "The bench endpoint is connected, but no agent driver is configured on the bench. "
                 "Chat has nowhere to land yet: set driver_command in the bridge config.");
        res.text = tp_strdup("");
        return res;
    }

    char *mcp_config = NULL;
    if (is_mcp) mcp_config = write_mcp_config(cfg, turn->session_id);

    Pump pump;
    memset(&pump, 0, sizeof pump);
    pump.cfg = cfg;
    pump.hooks = hooks;
    sb_init(&pump.full);

    if (!is_session) {
        /* ---- oneshot ---- */
        Spawned sp;
        char err[256];
        if (!spawn_driver(cfg, turn, mcp_config, &sp, err, sizeof err)) {
            res.state = DRV_ERROR;
            res.exit_code = -1;
            snprintf(res.error, sizeof res.error, "the driver process could not be started: %s", err);
            res.text = tp_strdup("");
            free(mcp_config);
            sb_free(&pump.full);
            return res;
        }
        g_current_pid = sp.pid;
        LineReader out_lr, err_lr;
        lr_init(&out_lr, sp.out_fd);
        lr_init(&err_lr, sp.err_fd);
        if (is_btp) {
            char *frame = btp_turn_frame(turn, turn->assembled);
            write_all_fd(sp.in_fd, frame, strlen(frame));
            write_all_fd(sp.in_fd, "\n", 1);
            free(frame);
            /* stdin stays open: tool_result lines flow back. */
        } else {
            write_all_fd(sp.in_fd, turn->assembled, strlen(turn->assembled ? turn->assembled : ""));
            close(sp.in_fd);
            sp.in_fd = -1;
        }
        int exit_code = 0, reaped = 0;
        int end = pump_turn(&pump, sp.in_fd, &out_lr, &err_lr, is_btp, 0, NULL, 0,
                            sp.pid, &exit_code, &reaped);
        if (sp.in_fd >= 0) close(sp.in_fd);
        if (end == 2 || end == 3) {
            wait_exit(sp.pid, &exit_code);
            res.state = end == 2 ? DRV_STOPPED : DRV_PEER_GONE;
            if (end == 2) snprintf(res.error, sizeof res.error, "the turn was stopped");
        } else {
            wait_exit(sp.pid, &exit_code);
            res.exit_code = pump.final_seen ? pump.final_exit : exit_code;
            if (pump.protocol_error) {
                res.state = DRV_ERROR;
                snprintf(res.error, sizeof res.error, "the driver spoke malformed Bridge Tool Protocol");
            } else if (res.exit_code != 0) {
                res.state = DRV_ERROR;
                snprintf(res.error, sizeof res.error, "the driver exited with code %d", res.exit_code);
            } else res.state = DRV_OK;
        }
        bridge_journalf("driver exit pid=%ld code=%d session=%s", (long)sp.pid, res.exit_code, turn->session_id);
        close(sp.out_fd);
        close(sp.err_fd);
        g_current_pid = -1;
        res.text = pump.full.buf ? pump.full.buf : tp_strdup("");
        free(mcp_config);
        return res;
    }

    /* ---- session ---- */
    SessProc *s = find_session(turn->session_id, 1);
    if (!s) {
        res.state = DRV_ERROR;
        snprintf(res.error, sizeof res.error, "too many sessions for the bridge's session table");
        res.text = tp_strdup("");
        free(mcp_config);
        sb_free(&pump.full);
        return res;
    }
    if (s->failing_until_ms && tp_now_ms() < s->failing_until_ms) {
        res.state = DRV_FAILING;
        res.exit_code = -1;
        snprintf(res.error, sizeof res.error,
                 "driver_failing: this session's driver has crashed three times within ten minutes; "
                 "turns are refused until the bridge is restarted or the session is 30 minutes idle");
        res.text = tp_strdup("");
        free(mcp_config);
        sb_free(&pump.full);
        return res;
    }
    int was_alive = driver_session_alive(turn->session_id);
    int respawned = 0;
    if (!was_alive) {
        if (s->pid > 0 || s->last_used_ms) respawned = 1; /* had one before, it died */
        Spawned sp;
        char err[256];
        if (!spawn_driver(cfg, turn, mcp_config, &sp, err, sizeof err)) {
            res.state = DRV_ERROR;
            res.exit_code = -1;
            snprintf(res.error, sizeof res.error, "the driver process could not be started: %s", err);
            res.text = tp_strdup("");
            free(mcp_config);
            sb_free(&pump.full);
            return res;
        }
        s->pid = sp.pid;
        s->in_fd = sp.in_fd; s->out_fd = sp.out_fd; s->err_fd = sp.err_fd;
        lr_init(&s->out_lr, sp.out_fd);
        lr_init(&s->err_lr, sp.err_fd);
        if (respawned && hooks->on_activity)
            hooks->on_activity(hooks->ctx, "note",
                               "the session driver had exited; it was respawned and the journal transcript was replayed to it");
    }
    ((DriverTurn *)turn)->respawn_with_replay = respawned;
    g_current_pid = s->pid;
    const char *send_text = (turn->is_new_session || respawned) ? turn->assembled : turn->message;
    if (is_btp) {
        char *frame = btp_turn_frame(turn, send_text);
        write_all_fd(s->in_fd, frame, strlen(frame));
        write_all_fd(s->in_fd, "\n", 1);
        free(frame);
    } else {
        write_all_fd(s->in_fd, send_text ? send_text : "", strlen(send_text ? send_text : ""));
        if (!send_text || !*send_text || send_text[strlen(send_text) - 1] != '\n')
            write_all_fd(s->in_fd, "\n", 1);
    }
    int exit_code = 0, reaped = 0;
    int end = pump_turn(&pump, s->in_fd, &s->out_lr, &s->err_lr, is_btp, !is_btp,
                        cfg->driver_turn_marker, cfg->driver_idle_ms,
                        s->pid, &exit_code, &reaped);
    s->last_used_ms = tp_now_ms();
    if (end == 2 || end == 3) {
        /* Stop (or peer loss): kill the long-lived process per
         * agent.h stop semantics; the next turn respawns it. */
        if (s->pid > 0) { kill(s->pid, SIGKILL); wait_exit(s->pid, &exit_code); }
        bridge_journalf("driver exit pid=%ld code=%d session=%s (stopped)", (long)s->pid, exit_code, turn->session_id);
        if (s->out_fd >= 0) close(s->out_fd);
        if (s->err_fd >= 0) close(s->err_fd);
        if (s->in_fd >= 0) close(s->in_fd);
        s->pid = -1; s->in_fd = s->out_fd = s->err_fd = -1;
        res.state = end == 2 ? DRV_STOPPED : DRV_PEER_GONE;
        if (end == 2) snprintf(res.error, sizeof res.error, "the turn was stopped");
        res.exit_code = exit_code;
    } else if (end == 0) {
        /* EOF: the process exited mid-turn (or exactly at its end
         * in btp without a final). Reap and classify. */
        int code = 0;
        int had_final = pump.final_seen;
        if (s->pid > 0) wait_exit(s->pid, &code);
        bridge_journalf("driver exit pid=%ld code=%d session=%s", (long)s->pid, code, turn->session_id);
        if (s->out_fd >= 0) close(s->out_fd);
        if (s->err_fd >= 0) close(s->err_fd);
        if (s->in_fd >= 0) close(s->in_fd);
        s->pid = -1; s->in_fd = s->out_fd = s->err_fd = -1;
        note_crash(s);
        res.exit_code = had_final ? pump.final_exit : code;
        if (had_final && res.exit_code == 0 && !pump.protocol_error) res.state = DRV_OK;
        else if (had_final && pump.protocol_error) { res.state = DRV_ERROR; snprintf(res.error, sizeof res.error, "the driver spoke malformed Bridge Tool Protocol"); }
        else {
            res.state = DRV_DRIVER_GONE;
            snprintf(res.error, sizeof res.error, "the session driver exited during this turn (code %d)", code);
        }
    } else {
        /* Clean end (final / marker / idle): the process lives on. */
        res.exit_code = pump.final_seen ? pump.final_exit : 0;
        if (pump.protocol_error) { res.state = DRV_ERROR; snprintf(res.error, sizeof res.error, "the driver spoke malformed Bridge Tool Protocol"); }
        else if (res.exit_code != 0) { res.state = DRV_ERROR; snprintf(res.error, sizeof res.error, "the driver ended the turn with code %d", res.exit_code); }
        else res.state = DRV_OK;
    }
    g_current_pid = -1;
    res.text = pump.full.buf ? pump.full.buf : tp_strdup("");
    free(mcp_config);
    return res;
}

void driver_kill_current(void) {
    if (g_current_pid > 0) kill(g_current_pid, SIGKILL);
}

void driver_reap_idle(const BridgeConfig *cfg) {
    long now = tp_now_ms();
    long limit = (long)cfg->driver_session_idle_min * 60 * 1000;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        SessProc *s = &g_sessions[i];
        if (!s->session_id[0]) continue;
        if (s->failing_until_ms && now >= s->failing_until_ms) {
            s->failing_until_ms = 0;
            s->crash_count = 0;
        }
        if (s->pid > 0 && s->last_used_ms && now - s->last_used_ms > limit) {
            bridge_journalf("driver reap session=%s pid=%ld (idle over %d minutes)",
                            s->session_id, (long)s->pid, cfg->driver_session_idle_min);
            kill(s->pid, SIGTERM);
            int code;
            wait_exit(s->pid, &code);
            if (s->out_fd >= 0) close(s->out_fd);
            if (s->err_fd >= 0) close(s->err_fd);
            if (s->in_fd >= 0) close(s->in_fd);
            s->pid = -1; s->in_fd = s->out_fd = s->err_fd = -1;
        }
    }
}

void driver_shutdown_all(void) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        SessProc *s = &g_sessions[i];
        if (s->pid > 0) {
            kill(s->pid, SIGTERM);
            int code;
            wait_exit(s->pid, &code);
            s->pid = -1;
        }
    }
}
