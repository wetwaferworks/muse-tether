/* console.c - see console.h. Persistent shell sessions and
 * background jobs behind the ask-first gate.
 *
 * Structure: a small platform seam (spawn / write / pump /
 * poll-exit / kill / close for one child process with merged
 * stdout+stderr and a writable stdin) with a complete Windows
 * implementation (cmd.exe, redirected pipes, a kill-on-close job
 * object) and a complete POSIX one (/bin/sh, pipes, process
 * groups, PR_SET_PDEATHSIG on Linux). The tool layer above the
 * seam is platform-free: records, rings, caps, expiry, origin
 * ownership, gate subjects.
 *
 * Order of operations for every tool, following the filetools
 * discipline: parse, confine (when a cwd is given), build the
 * gate subject, check the gate, then act. The gate is checked
 * before any platform code runs, so in ask-first mode an
 * ungranted call never reaches the OS.
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

/* ---------------- output ring (pure) ---------------- */

void tether_console_ring_init(TetherConsoleRing *ring, size_t cap) {
    ring->data = NULL;
    ring->cap = 0;
    ring->head = 0;
    ring->len = 0;
    ring->dropped_total = 0;
    ring->dropped_pending = 0;
    if (cap == 0) cap = TETHER_CONSOLE_RING_CAP;
    ring->data = (char *)malloc(cap);
    if (ring->data) ring->cap = cap;
}

void tether_console_ring_free(TetherConsoleRing *ring) {
    free(ring->data);
    ring->data = NULL;
    ring->cap = 0;
    ring->head = 0;
    ring->len = 0;
}

void tether_console_ring_push(TetherConsoleRing *ring,
                              const char *bytes, size_t n) {
    if (!ring->data || ring->cap == 0 || n == 0) return;
    if (n >= ring->cap) {
        /* The chunk alone overfills the ring: keep its tail. */
        ring->dropped_total += ring->len + (n - ring->cap);
        ring->dropped_pending += ring->len + (n - ring->cap);
        bytes += n - ring->cap;
        n = ring->cap;
        ring->head = 0;
        ring->len = 0;
    } else if (ring->len + n > ring->cap) {
        size_t drop = ring->len + n - ring->cap;
        ring->head = (ring->head + drop) % ring->cap;
        ring->len -= drop;
        ring->dropped_total += drop;
        ring->dropped_pending += drop;
    }
    size_t tail = (ring->head + ring->len) % ring->cap;
    size_t first = ring->cap - tail;
    if (first > n) first = n;
    memcpy(ring->data + tail, bytes, first);
    if (n > first) memcpy(ring->data, bytes + first, n - first);
    ring->len += n;
}

size_t tether_console_ring_drain(TetherConsoleRing *ring,
                                 char *dst, size_t dst_cap) {
    if (!ring->data || dst_cap == 0) return 0;
    size_t n = ring->len < dst_cap ? ring->len : dst_cap;
    size_t first = ring->cap - ring->head;
    if (first > n) first = n;
    memcpy(dst, ring->data + ring->head, first);
    if (n > first) memcpy(dst + first, ring->data, n - first);
    ring->head = (ring->head + n) % ring->cap;
    ring->len -= n;
    if (ring->len == 0) ring->head = 0;
    return n;
}

unsigned long long tether_console_ring_take_dropped(
    TetherConsoleRing *ring) {
    unsigned long long n = ring->dropped_pending;
    ring->dropped_pending = 0;
    return n;
}

/* ---------------- ids (pure) ---------------- */

int tether_console_parse_id(const char *text, int *is_job, long *num) {
    if (!text || (text[0] != 's' && text[0] != 'j')) return 0;
    const char *p = text + 1;
    if (!*p || *p == '0') return 0; /* empty, or a leading zero */
    long v = 0;
    int digits = 0;
    while (*p) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10 + (*p - '0');
        if (++digits > 9) return 0;
        p++;
    }
    if (v < 1) return 0;
    if (is_job) *is_job = (text[0] == 'j');
    if (num) *num = v;
    return 1;
}

/* ---------------- time ---------------- */

static long long console_now_ms(void) {
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static void console_sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* How long one proc_write waits for the child to take input
 * before the write is refused, on BOTH platforms. Input is
 * interactive typing or a command line; a child that has not
 * read for this long is busy (or stuck), and the honest answer
 * is a failed write, never a parked server. */
#define PROC_WRITE_DEADLINE_MS 2000

/* ---------------- the platform seam ----------------
 * One child process: merged stdout/stderr readable without
 * blocking, stdin writable, an exit that can be polled, and a
 * kill that ends it. */

typedef struct {
#ifdef _WIN32
    HANDLE process;
    HANDLE thread;
    HANDLE in_wr;  /* our end of the child's stdin */
    HANDLE out_rd; /* our end of the child's stdout+stderr */
    HANDLE job;    /* this child and the processes it starts */
    TetherConsoleRing *output_ring; /* retain output while writing */
#else
    pid_t pid;
    int in_wr;
    int out_rd;
    int reaped;
    int exit_code; /* valid once exit_known is set */
    int exit_known;
#endif
    int started;
} ConsoleProc;

#ifdef _WIN32

/* Every console child joins this job object; KILL_ON_JOB_CLOSE
 * means the server's exit (or crash) closes the handle and the
 * OS terminates every session and job with it. */
static HANDLE g_kill_job = NULL;
static volatile LONG g_stdin_pipe_seq = 0;

static void console_ensure_kill_job(void) {
    if (g_kill_job) return;
    g_kill_job = CreateJobObjectA(NULL, NULL);
    if (!g_kill_job) return;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    memset(&info, 0, sizeof info);
    info.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_kill_job, JobObjectExtendedLimitInformation,
                            &info, sizeof info);
}

static int proc_spawn(ConsoleProc *p, int is_shell,
                      const char *command, const char *cwd) {
    memset(p, 0, sizeof *p);
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;
    HANDLE out_rd = NULL, out_wr = NULL, in_rd = NULL, in_wr = NULL;
    if (!CreatePipe(&out_rd, &out_wr, &sa, 0)) return 0;
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);
    /* CreatePipe returns synchronous handles, which ignore OVERLAPPED.
     * A local named pipe lets proc_write cancel a blocked write. Only
     * the child's synchronous read end is inherited. */
    LONG pipe_seq = InterlockedIncrement(&g_stdin_pipe_seq);
    char pipe_name[96];
    snprintf(pipe_name, sizeof pipe_name,
             "\\\\.\\pipe\\muse-tether-stdin-%lu-%lu",
             (unsigned long)GetCurrentProcessId(), (unsigned long)pipe_seq);
    in_wr = CreateNamedPipeA(pipe_name,
             PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED |
             FILE_FLAG_FIRST_PIPE_INSTANCE,
             PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
             1, 4096, 4096, 0, NULL);
    if (in_wr == INVALID_HANDLE_VALUE) {
        CloseHandle(out_rd);
        CloseHandle(out_wr);
        return 0;
    }
    in_rd = CreateFileA(pipe_name, GENERIC_READ, 0, &sa, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (in_rd == INVALID_HANDLE_VALUE) {
        CloseHandle(in_wr);
        CloseHandle(out_rd);
        CloseHandle(out_wr);
        return 0;
    }

    char cmdline[8192];
    if (is_shell) {
        snprintf(cmdline, sizeof cmdline, "cmd.exe");
    } else {
        if (snprintf(cmdline, sizeof cmdline, "cmd.exe /C %s", command)
                >= (int)sizeof cmdline) {
            CloseHandle(out_rd); CloseHandle(out_wr);
            CloseHandle(in_rd); CloseHandle(in_wr);
            return 0;
        }
    }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = out_wr;
    si.hStdError = out_wr;
    si.hStdInput = in_rd;
    /* Suspended, so the child joins the kill job before it can
     * run (and before it could spawn anything outside it). */
    if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        NULL, (cwd && *cwd) ? cwd : NULL, &si, &pi)) {
        CloseHandle(out_rd); CloseHandle(out_wr);
        CloseHandle(in_rd); CloseHandle(in_wr);
        return 0;
    }
    CloseHandle(out_wr);
    CloseHandle(in_rd);
    console_ensure_kill_job();
    if (g_kill_job)
        AssignProcessToJobObject(g_kill_job, pi.hProcess);
    /* A nested job lets one session end without ending the others.
     * Create it while the child is still suspended. */
    p->job = CreateJobObjectA(NULL, NULL);
    if (p->job && !AssignProcessToJobObject(p->job, pi.hProcess)) {
        CloseHandle(p->job);
        p->job = NULL;
    }
    ResumeThread(pi.hThread);
    p->process = pi.hProcess;
    p->thread = pi.hThread;
    p->in_wr = in_wr;
    p->out_rd = out_rd;
    p->started = 1;
    return 1;
}

static DWORD wait_for_write(ConsoleProc *p, HANDLE done, long long deadline) {
    if (!p->output_ring) {
        long long left = deadline - console_now_ms();
        return WaitForSingleObject(done, left > 0 ? (DWORD)left : 0);
    }
    for (;;) {
        /* The child may block on its echoed output before it reads
         * more input. Keep that output in the session's ring. */
        DWORD avail = 0;
        if (PeekNamedPipe(p->out_rd, NULL, 0, NULL, &avail, NULL) && avail) {
            char chunk[4096];
            DWORD wrote = 0;
            DWORD want = avail < sizeof chunk ? avail : (DWORD)sizeof chunk;
            if (ReadFile(p->out_rd, chunk, want, &wrote, NULL) && wrote)
                tether_console_ring_push(p->output_ring, chunk, wrote);
        }
        long long left = deadline - console_now_ms();
        if (left <= 0) return WaitForSingleObject(done, 0);
        DWORD slice = left < 10 ? (DWORD)left : 10;
        DWORD result = WaitForSingleObject(done, slice);
        if (result != WAIT_TIMEOUT) return result;
    }
}

static int proc_write(ConsoleProc *p, const char *bytes, size_t n) {
    /* The POSIX branch's discipline, brought to parity (the
     * 2026-12-30 reliability fix): a session busy running a long
     * foreground command does not read its stdin, so writes fill
     * the pipe and a plain blocking WriteFile parks the serving
     * thread inside dispatch indefinitely... the same wedge
     * shape as the listener's, one level down. Each write is
     * therefore issued overlapped (the local named pipe supports
     * overlapped I/O) and waited on against the one deadline
     * for the whole call; a write the child has not taken in
     * time is cancelled and refused, never left to complete
     * whenever it pleases. The cancelled operation is collected
     * before the OVERLAPPED goes out of scope, so no write can
     * land late, out of order, after the refusal. */
    long long deadline = console_now_ms() + PROC_WRITE_DEADLINE_MS;
    HANDLE done = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!done) return 0;
    size_t sent = 0;
    int ok = 1;
    while (sent < n) {
        long long left = deadline - console_now_ms();
        if (left <= 0) { ok = 0; break; }
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = done;
        ResetEvent(done);
        DWORD wrote = 0;
        if (!WriteFile(p->in_wr, bytes + sent, (DWORD)(n - sent),
                       &wrote, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) { ok = 0; break; }
            if (wait_for_write(p, done, deadline) != WAIT_OBJECT_0) {
                CancelIoEx(p->in_wr, &ov);
                /* Wait for the cancellation to settle: the
                 * operation must be finished with the buffer
                 * before this call returns. */
                GetOverlappedResult(p->in_wr, &ov, &wrote, TRUE);
                ok = 0;
                break;
            }
            if (!GetOverlappedResult(p->in_wr, &ov, &wrote, FALSE)) {
                ok = 0;
                break;
            }
        }
        if (wrote == 0) { ok = 0; break; }
        sent += wrote;
    }
    CloseHandle(done);
    return ok;
}

static void proc_pump(ConsoleProc *p, TetherConsoleRing *ring) {
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(p->out_rd, NULL, 0, NULL, &avail, NULL))
            return; /* broken pipe: nothing more can arrive */
        if (avail == 0) return;
        char chunk[4096];
        DWORD want = avail < sizeof chunk ? avail : (DWORD)sizeof chunk;
        DWORD got = 0;
        if (!ReadFile(p->out_rd, chunk, want, &got, NULL) || got == 0)
            return;
        tether_console_ring_push(ring, chunk, got);
    }
}

static int proc_poll_exit(ConsoleProc *p, int *exit_code) {
    if (WaitForSingleObject(p->process, 0) != WAIT_OBJECT_0) return 0;
    DWORD code = 0;
    GetExitCodeProcess(p->process, &code);
    if (exit_code) *exit_code = (int)code;
    return 1;
}

static void proc_kill(ConsoleProc *p) {
    if (!p->job || !TerminateJobObject(p->job, 1))
        TerminateProcess(p->process, 1);
    WaitForSingleObject(p->process, 2000);
}

static void proc_close(ConsoleProc *p) {
    if (p->job) CloseHandle(p->job);
    if (p->in_wr) CloseHandle(p->in_wr);
    if (p->out_rd) CloseHandle(p->out_rd);
    if (p->thread) CloseHandle(p->thread);
    if (p->process) CloseHandle(p->process);
    memset(p, 0, sizeof *p);
}

#else /* POSIX */

static int proc_spawn(ConsoleProc *p, int is_shell,
                      const char *command, const char *cwd) {
    memset(p, 0, sizeof *p);
    p->pid = -1;
    p->in_wr = -1;
    p->out_rd = -1;
    /* A write to a dead child's stdin must fail the call, never
     * kill the server with SIGPIPE. */
    signal(SIGPIPE, SIG_IGN);
    int out_pipe[2], in_pipe[2];
    if (pipe(out_pipe) != 0) return 0;
    if (pipe(in_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return 0;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        close(in_pipe[0]); close(in_pipe[1]);
        return 0;
    }
    if (pid == 0) {
        /* Own session, so the kill reaches the whole group
         * (a job's children die with it), and a death signal
         * tied to the server's own life. */
        setsid();
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(out_pipe[1], STDERR_FILENO);
        close(out_pipe[0]); close(out_pipe[1]);
        close(in_pipe[0]); close(in_pipe[1]);
        /* Nothing else the server holds is the child's
         * business: the listener socket, the journal, and every
         * other session's and job's pipes would otherwise leak
         * into the child (visible in its /proc/self/fd, and an
         * inherited pipe write end would hold that pipe open
         * past its owner's death). Close everything past
         * stderr; spawn is human-paced, so the sweep's cost is
         * noise. */
        long maxfd = sysconf(_SC_OPEN_MAX);
        if (maxfd < 0 || maxfd > 65536) maxfd = 65536;
        for (long fd = 3; fd < maxfd; fd++) close((int)fd);
        if (cwd && *cwd && chdir(cwd) != 0) _exit(127);
        if (is_shell)
            execl("/bin/sh", "sh", (char *)NULL);
        else
            execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    close(out_pipe[1]);
    close(in_pipe[0]);
    int flags = fcntl(out_pipe[0], F_GETFL, 0);
    fcntl(out_pipe[0], F_SETFL, flags | O_NONBLOCK);
    /* The stdin fd is nonblocking too: proc_write paces itself
     * with poll(), and a blocking write larger than the pipe's
     * free space would park mid-write (see proc_write). */
    flags = fcntl(in_pipe[1], F_GETFL, 0);
    fcntl(in_pipe[1], F_SETFL, flags | O_NONBLOCK);
    p->pid = pid;
    p->in_wr = in_pipe[1];
    p->out_rd = out_pipe[0];
    p->started = 1;
    return 1;
}

static int proc_write(ConsoleProc *p, const char *bytes, size_t n) {
    /* A session busy running a long foreground command does not
     * read its stdin, so a stream of writes fills the pipe (a
     * handful of maximum-size shell_write calls) and the input
     * has nowhere to go. Two halves keep that from parking the
     * server: the fd is nonblocking (set at spawn), so write()
     * itself can never park, not even mid-write when the free
     * space is smaller than the chunk; and poll() paces the
     * retries against a deadline, so what the child has not
     * taken in time is refused and the tool call fails plainly.
     * (poll() alone is not enough: it promises some room, and a
     * blocking write larger than that room still parks.) */
    long long deadline = console_now_ms() + PROC_WRITE_DEADLINE_MS;
    size_t sent = 0;
    while (sent < n) {
        long long left = deadline - console_now_ms();
        if (left <= 0) return 0;
        struct pollfd pfd;
        pfd.fd = p->in_wr;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, (int)left);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (pr == 0) return 0; /* deadline: the child is not reading */
        ssize_t w = write(p->in_wr, bytes + sent, n - sent);
        if (w < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return 0;
        }
        if (w == 0) return 0;
        sent += (size_t)w;
    }
    return 1;
}

static void proc_pump(ConsoleProc *p, TetherConsoleRing *ring) {
    for (;;) {
        char chunk[4096];
        ssize_t got = read(p->out_rd, chunk, sizeof chunk);
        if (got > 0) {
            tether_console_ring_push(ring, chunk, (size_t)got);
            continue;
        }
        if (got < 0 && errno == EINTR) continue;
        return; /* EAGAIN (nothing now) or 0 (EOF) */
    }
}

static void proc_note_status(ConsoleProc *p, int status) {
    if (WIFEXITED(status)) p->exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) p->exit_code = 128 + WTERMSIG(status);
    else p->exit_code = -1;
    p->exit_known = 1;
}

static int proc_poll_exit(ConsoleProc *p, int *exit_code) {
    if (p->reaped) {
        /* Already reaped (by proc_kill, typically): the status
         * it died with was remembered there. Reporting the
         * caller-initialized placeholder instead would put a
         * fabricated exit code in the record. */
        if (exit_code && p->exit_known) *exit_code = p->exit_code;
        return p->exit_known;
    }
    int status = 0;
    pid_t w = waitpid(p->pid, &status, WNOHANG);
    if (w != p->pid) return 0;
    p->reaped = 1;
    proc_note_status(p, status);
    if (exit_code) *exit_code = p->exit_code;
    return 1;
}

static void proc_kill(ConsoleProc *p) {
    if (p->reaped) return;
    /* The child is a session leader: the negative pid kills
     * the whole group. Fall back to the bare pid if the group
     * is already gone. */
    if (kill(-p->pid, SIGKILL) != 0) kill(p->pid, SIGKILL);
    int status = 0;
    while (waitpid(p->pid, &status, 0) < 0 && errno == EINTR) {
    }
    p->reaped = 1;
    proc_note_status(p, status);
}

static void proc_close(ConsoleProc *p) {
    if (p->in_wr >= 0) close(p->in_wr);
    if (p->out_rd >= 0) close(p->out_rd);
    memset(p, 0, sizeof *p);
    p->pid = -1;
    p->in_wr = -1;
    p->out_rd = -1;
}

#endif /* _WIN32 */

/* ---------------- records and housekeeping ---------------- */

typedef struct {
    int used;
    long id;
    char origin[32];
    ConsoleProc proc;
    TetherConsoleRing ring;
    long long started_ms;
    long long touched_ms;
    int exited;
    int exit_code;
    char cwd[TETHER_PATH_MAX];     /* canonical start dir, or "" */
    char command[512];             /* jobs: the command, onelined */
} ConsoleRec;

static ConsoleRec g_sessions[TETHER_CONSOLE_MAX_SESSIONS];
static ConsoleRec g_jobs[TETHER_CONSOLE_MAX_JOBS];
static long g_next_session = 1;
static long g_next_job = 1;
static long long g_idle_timeout_ms = TETHER_CONSOLE_IDLE_TIMEOUT_MS;

static void rec_release(ConsoleRec *r) {
    if (!r->used) return;
    if (!r->exited) proc_kill(&r->proc);
    proc_close(&r->proc);
    tether_console_ring_free(&r->ring);
    memset(r, 0, sizeof *r);
}

/* Bring every record up to date: drain what its process has
 * printed, note exits, and expire idle sessions. Runs inside
 * every gated console call, after the gate. */
static void console_housekeeping(void) {
    long long now = console_now_ms();
    for (int i = 0; i < TETHER_CONSOLE_MAX_SESSIONS; i++) {
        ConsoleRec *r = &g_sessions[i];
        if (!r->used) continue;
        if (!r->exited) {
            proc_pump(&r->proc, &r->ring);
            int code = 0;
            if (proc_poll_exit(&r->proc, &code)) {
                r->exited = 1;
                r->exit_code = code;
            }
        }
        if (now - r->touched_ms > g_idle_timeout_ms) {
            /* Idle expiry applies to a session whether or not
             * its shell already exited: the slot is the scarce
             * thing. */
            rec_release(r);
        }
    }
    for (int i = 0; i < TETHER_CONSOLE_MAX_JOBS; i++) {
        ConsoleRec *r = &g_jobs[i];
        if (!r->used || r->exited) continue;
        proc_pump(&r->proc, &r->ring);
        int code = 0;
        if (proc_poll_exit(&r->proc, &code)) {
            r->exited = 1;
            r->exit_code = code;
        }
    }
}

void tether_console_stop_all(void) {
    for (int i = 0; i < TETHER_CONSOLE_MAX_SESSIONS; i++)
        rec_release(&g_sessions[i]);
    for (int i = 0; i < TETHER_CONSOLE_MAX_JOBS; i++)
        rec_release(&g_jobs[i]);
}

void tether_console_reset_state(void) {
    tether_console_stop_all();
    g_next_session = 1;
    g_next_job = 1;
    g_idle_timeout_ms = TETHER_CONSOLE_IDLE_TIMEOUT_MS;
}

void tether_console_set_idle_timeout_ms(long long ms) {
    g_idle_timeout_ms = ms > 0 ? ms : TETHER_CONSOLE_IDLE_TIMEOUT_MS;
}

/* ---------------- gate and confinement (house shapes) -------- */

/* Run the generalized gate for a subject. On refusal the
 * standard permission text is in out and 0 is returned
 * (systools' shape). */
static int gate_or_explain(TetherConfig *cfg, const char *origin,
                           const char *subject, StrBuf *out) {
    if (tether_permission_check_from(cfg, origin, subject)) return 1;
    sb_printf(out,
              "Permission not granted. Muse Tether is in ask-first mode and no "
              "grant pattern in grants.txt matches this call's subject. The "
              "request has been recorded in permission-requests.log in the "
              "Muse Tether data directory. The machine's owner can allow it "
              "once from the app, or allow it forever by adding a matching "
              "pattern to grants.txt.\n"
              "Subject: %s", subject);
    return 0;
}

/* Confine an optional cwd argument the file tools' way. Returns
 * 1 when canon holds the canonical directory (or the argument
 * was absent and canon is empty); on refusal the text is in out
 * and 0 is returned. Runs before the gate, so a confinement
 * refusal records nothing (the filetools order). */
static int confine_cwd_or_explain(TetherConfig *cfg, const Json *args,
                                  const char *tool, StrBuf *out,
                                  char *canon, size_t canon_len) {
    canon[0] = '\0';
    const char *cwd = json_get_string(args, "cwd", NULL);
    if (!cwd || !*cwd) return 1;
    if (cfg->file_root_count == 0) {
        sb_printf(out,
                  "%s: no file roots are configured on this machine, so a "
                  "starting directory cannot be confined and is refused. "
                  "The owner can add file_root lines to tether.conf in the "
                  "Muse Tether data directory, or omit 'cwd'.", tool);
        return 0;
    }
    if (!tether_confine_path(cfg, cwd, canon, canon_len)) {
        sb_printf(out,
                  "%s: '%s' is outside the configured file roots. A "
                  "session or job starting directory must lie inside a "
                  "file_root from tether.conf.", tool, cwd);
        return 0;
    }
    return 1;
}

static ConsoleRec *find_rec(ConsoleRec *table, int count, long id) {
    for (int i = 0; i < count; i++)
        if (table[i].used && table[i].id == id) return &table[i];
    return NULL;
}

static ConsoleRec *free_rec(ConsoleRec *table, int count) {
    for (int i = 0; i < count; i++)
        if (!table[i].used) return &table[i];
    return NULL;
}

/* Ownership: a record answers only to the origin that opened
 * it. Returns 1 when the caller owns it; on refusal the text
 * is in out. */
static int own_or_explain(ConsoleRec *r, const char *origin,
                          const char *tool, const char *kind,
                          const char *id_text, StrBuf *out) {
    if (strcmp(r->origin, origin ? origin : "") == 0) return 1;
    sb_printf(out,
              "%s: %s %s belongs to connection origin '%s'. Sessions "
              "and jobs are private to the origin that opened them; "
              "another origin can see that they exist but cannot "
              "read, write, close, or kill them.",
              tool, kind, id_text, r->origin);
    return 0;
}

/* Validate an id argument's shape (well-formed, right kind)
 * before the gate: a malformed id records nothing, the
 * filetools/browser order for invalid arguments. On success
 * the raw text is in id_text, the number in *num_out, and 1
 * is returned; on failure the text is in out and 0 returned. */
static int parse_id_or_explain(const Json *args, const char *tool,
                               const char *arg_key, int want_job,
                               char *id_text, size_t id_text_len,
                               long *num_out, StrBuf *out) {
    const char *raw = json_get_string(args, arg_key, NULL);
    if (!raw || !*raw) {
        sb_printf(out, "%s: missing required argument '%s'.", tool, arg_key);
        return 0;
    }
    int is_job = 0;
    long num = 0;
    if (!tether_console_parse_id(raw, &is_job, &num)) {
        sb_printf(out,
                  "%s: '%s' is not a well-formed %s id (ids look like "
                  "'%s1').", tool, raw, want_job ? "job" : "session",
                  want_job ? "j" : "s");
        return 0;
    }
    if (is_job != want_job) {
        sb_printf(out,
                  "%s: '%s' is a %s id; this tool takes a %s id.",
                  tool, raw, is_job ? "job" : "session",
                  want_job ? "job" : "session");
        return 0;
    }
    snprintf(id_text, id_text_len, "%s", raw);
    if (num_out) *num_out = num;
    return 1;
}

/* Find a record by number after the gate. On failure the
 * text is in out and NULL is returned. */
static ConsoleRec *find_or_explain(const char *tool, int want_job,
                                   long num, const char *id_text,
                                   StrBuf *out) {
    ConsoleRec *r = find_rec(want_job ? g_jobs : g_sessions,
                             want_job ? TETHER_CONSOLE_MAX_JOBS
                                      : TETHER_CONSOLE_MAX_SESSIONS,
                             num);
    if (!r) {
        if (want_job)
            sb_printf(out,
                      "%s: no job '%s'. Finished jobs are reaped when "
                      "the %d-job table needs a slot for a new start.",
                      tool, id_text, TETHER_CONSOLE_MAX_JOBS);
        else
            sb_printf(out,
                      "%s: no live session '%s'. Sessions end by "
                      "shell_close, by the kill switch, or after %d "
                      "minutes idle.", tool, id_text,
                      (int)(TETHER_CONSOLE_IDLE_TIMEOUT_MS / 60000));
        return NULL;
    }
    return r;
}

/* Drain composition shared by shell_read and job_output: the
 * dropped-bytes marker first (it describes the oldest loss),
 * then the bytes, then the truncation note when more remains. */
static void emit_drain(ConsoleRec *r, StrBuf *out) {
    unsigned long long dropped =
        tether_console_ring_take_dropped(&r->ring);
    char *buf = (char *)malloc(TETHER_CONSOLE_READ_CAP);
    size_t n = 0;
    if (buf) {
        n = tether_console_ring_drain(&r->ring, buf,
                                      TETHER_CONSOLE_READ_CAP);
    }
    sb_puts(out, "--- output ---\n");
    if (dropped)
        sb_printf(out,
                  "[console: %llu bytes of earlier output were dropped; "
                  "the buffer holds the newest %d KiB]\n",
                  dropped, (int)(TETHER_CONSOLE_RING_CAP / 1024));
    if (n) sb_putn(out, buf, n);
    if (r->ring.len > 0) {
        sb_printf(out,
                  "\n[output truncated: %zu bytes remain buffered; "
                  "call again to drain more]", r->ring.len);
    } else if (n == 0 && !dropped) {
        sb_puts(out, r->exited ? "(no output)\n" : "(no new output)\n");
    }
    free(buf);
}

/* Give a just-written-to (or just-started) process a brief
 * grace to answer, so a write/read pair usually completes in
 * one round trip. Bounded at ~300 ms and stops the moment
 * output exists or the process exits. */
static void grace_pump(ConsoleRec *r) {
    if (r->exited || r->ring.len > 0) return;
    for (int waited = 0; waited < 300 && !r->exited && r->ring.len == 0;
         waited += 15) {
        console_sleep_ms(15);
        proc_pump(&r->proc, &r->ring);
        int code = 0;
        if (proc_poll_exit(&r->proc, &code)) {
            r->exited = 1;
            r->exit_code = code;
            proc_pump(&r->proc, &r->ring); /* the final drain */
        }
    }
}

/* ---------------- shell sessions ---------------- */

static int tool_shell_open(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    char canon[TETHER_PATH_MAX];
    if (!confine_cwd_or_explain(cfg, args, "shell_open", out,
                                canon, sizeof canon))
        return 1;
    char subject[TETHER_PATH_MAX + 32];
    if (canon[0])
        snprintf(subject, sizeof subject, "shell_open %s", canon);
    else
        snprintf(subject, sizeof subject, "shell_open");
    if (summary) tether_oneline(summary, summary_len, subject, 160);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    console_housekeeping();
    ConsoleRec *r = free_rec(g_sessions, TETHER_CONSOLE_MAX_SESSIONS);
    if (!r) {
        sb_printf(out,
                  "shell_open: %d sessions are already live (the cap). "
                  "Close one with shell_close, or let an idle session "
                  "expire.", TETHER_CONSOLE_MAX_SESSIONS);
        return 1;
    }
    if (!proc_spawn(&r->proc, 1, NULL, canon)) {
        sb_puts(out, "shell_open: the shell process could not be "
                     "started on this machine.");
        return 1;
    }
    r->used = 1;
    r->id = g_next_session++;
    snprintf(r->origin, sizeof r->origin, "%s", origin ? origin : "");
    tether_console_ring_init(&r->ring, TETHER_CONSOLE_RING_CAP);
    r->started_ms = r->touched_ms = console_now_ms();
    r->exited = 0;
    r->exit_code = 0;
    snprintf(r->cwd, sizeof r->cwd, "%s", canon);
    r->command[0] = '\0';
    sb_printf(out, "session: s%ld\norigin: %s\nshell: %s\ncwd: %s\n"
                   "state: running\n",
              r->id, r->origin,
#ifdef _WIN32
              "cmd.exe",
#else
              "/bin/sh",
#endif
              canon[0] ? canon : "(server working directory)");
    return 0;
}

static int tool_shell_write(TetherConfig *cfg, const char *origin,
                            const Json *args, StrBuf *out,
                            char *summary, size_t summary_len) {
    const char *raw_id = json_get_string(args, "session", NULL);
    const char *text = json_get_string(args, "text", NULL);
    if (!raw_id || !*raw_id) {
        sb_puts(out, "shell_write: missing required argument 'session'.");
        return 1;
    }
    if (!text) {
        sb_puts(out, "shell_write: missing required argument 'text'.");
        return 1;
    }
    /* The subject is the text itself, as shell_exec's subject is
     * the command: the owner's grants and Allow cards see the
     * actual line that will reach the shell. */
    if (summary) tether_oneline(summary, summary_len, text, 160);
    if (!gate_or_explain(cfg, origin, text, out)) return 1;
    if (strlen(text) > TETHER_CONSOLE_WRITE_CAP) {
        sb_printf(out,
                  "shell_write: %zu bytes is over the %d-byte per-call "
                  "cap. Refusing; split the input across calls.",
                  strlen(text), TETHER_CONSOLE_WRITE_CAP);
        return 1;
    }
    console_housekeeping();
    char id_text[32];
    long num = 0;
    if (!parse_id_or_explain(args, "shell_write", "session", 0,
                             id_text, sizeof id_text, &num, out))
        return 1;
    ConsoleRec *r = find_or_explain("shell_write", 0, num, id_text, out);
    if (!r) return 1;
    if (!own_or_explain(r, origin, "shell_write", "session", id_text, out))
        return 1;
    if (r->exited) {
        sb_printf(out,
                  "shell_write: session %s has exited (exit_code: %d); "
                  "its remaining output can still be read with "
                  "shell_read. Open a new session for more input.",
                  id_text, r->exit_code);
        return 1;
    }
    size_t n = strlen(text);
#ifdef _WIN32
    r->proc.output_ring = &r->ring;
#endif
    int ok = proc_write(&r->proc, text, n);
    if (ok && (n == 0 || text[n - 1] != '\n')) {
        /* One call sends one line: complete it. */
#ifdef _WIN32
        ok = proc_write(&r->proc, "\r\n", 2);
#else
        ok = proc_write(&r->proc, "\n", 1);
#endif
    }
    r->touched_ms = console_now_ms();
    if (!ok) {
        sb_printf(out,
                  "shell_write: writing to session %s failed (the "
                  "shell may have exited).", id_text);
        return 1;
    }
    proc_pump(&r->proc, &r->ring);
    sb_printf(out, "shell_write: sent %zu bytes to session %s.\n",
              n, id_text);
    return 0;
}

static int tool_shell_read(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    char id_text[32];
    long num = 0;
    if (!parse_id_or_explain(args, "shell_read", "session", 0,
                             id_text, sizeof id_text, &num, out))
        return 1;
    char subject[64];
    snprintf(subject, sizeof subject, "shell_read %s", id_text);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    console_housekeeping();
    ConsoleRec *r = find_or_explain("shell_read", 0, num, id_text, out);
    if (!r) return 1;
    if (!own_or_explain(r, origin, "shell_read", "session", id_text, out))
        return 1;
    grace_pump(r);
    r->touched_ms = console_now_ms();
    sb_printf(out, "session: %s\nstate: %s\n", id_text,
              r->exited ? "exited" : "running");
    if (r->exited) sb_printf(out, "exit_code: %d\n", r->exit_code);
    emit_drain(r, out);
    return 0;
}

static int tool_shell_close(TetherConfig *cfg, const char *origin,
                            const Json *args, StrBuf *out,
                            char *summary, size_t summary_len) {
    char id_text[32];
    long num = 0;
    if (!parse_id_or_explain(args, "shell_close", "session", 0,
                             id_text, sizeof id_text, &num, out))
        return 1;
    char subject[64];
    snprintf(subject, sizeof subject, "shell_close %s", id_text);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    console_housekeeping();
    ConsoleRec *r = find_or_explain("shell_close", 0, num, id_text, out);
    if (!r) return 1;
    if (!own_or_explain(r, origin, "shell_close", "session", id_text, out))
        return 1;
    int was_exited = r->exited;
    int code = r->exit_code;
    rec_release(r);
    if (was_exited)
        sb_printf(out, "shell_close: session %s closed (it had already "
                       "exited, exit_code: %d).\n", id_text, code);
    else
        sb_printf(out, "shell_close: session %s closed; its shell "
                       "process was terminated.\n", id_text);
    return 0;
}

static int tool_shell_sessions(TetherConfig *cfg, const char *origin,
                               StrBuf *out, char *summary,
                               size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "shell_sessions");
    if (!gate_or_explain(cfg, origin, "shell_sessions", out)) return 1;
    console_housekeeping();
    long long now = console_now_ms();
    sb_puts(out, "sessions:\n");
    int count = 0;
    for (int i = 0; i < TETHER_CONSOLE_MAX_SESSIONS; i++) {
        ConsoleRec *r = &g_sessions[i];
        if (!r->used) continue;
        sb_printf(out,
                  "s%ld\torigin: %s\tage: %llds\tidle: %llds\tstate: %s\t"
                  "cwd: %s\n",
                  r->id, r->origin,
                  (now - r->started_ms) / 1000,
                  (now - r->touched_ms) / 1000,
                  r->exited ? "exited" : "running",
                  r->cwd[0] ? r->cwd : "(server working directory)");
        count++;
    }
    if (count == 0) sb_puts(out, "(none)\n");
    sb_printf(out, "count: %d\n", count);
    return 0;
}

/* ---------------- background jobs ---------------- */

static int tool_job_start(TetherConfig *cfg, const char *origin,
                          const Json *args, StrBuf *out,
                          char *summary, size_t summary_len) {
    const char *command = json_get_string(args, "command", NULL);
    if (!command || !*command) {
        sb_puts(out, "job_start: missing required argument 'command'.");
        return 1;
    }
    char canon[TETHER_PATH_MAX];
    if (!confine_cwd_or_explain(cfg, args, "job_start", out,
                                canon, sizeof canon))
        return 1;
    /* The subject is the command itself, as shell_exec's is. */
    if (summary) tether_oneline(summary, summary_len, command, 160);
    if (!gate_or_explain(cfg, origin, command, out)) return 1;

    console_housekeeping();
    ConsoleRec *r = free_rec(g_jobs, TETHER_CONSOLE_MAX_JOBS);
    if (!r) {
        /* Reap the oldest finished job to make room; its
         * buffered output goes with it (documented behavior). */
        ConsoleRec *oldest = NULL;
        for (int i = 0; i < TETHER_CONSOLE_MAX_JOBS; i++) {
            if (g_jobs[i].used && g_jobs[i].exited &&
                (!oldest || g_jobs[i].started_ms < oldest->started_ms))
                oldest = &g_jobs[i];
        }
        if (oldest) rec_release(oldest);
        r = free_rec(g_jobs, TETHER_CONSOLE_MAX_JOBS);
    }
    if (!r) {
        sb_printf(out,
                  "job_start: all %d job slots are held by running "
                  "jobs. Wait for one to finish or kill it with "
                  "job_kill.", TETHER_CONSOLE_MAX_JOBS);
        return 1;
    }
    if (!proc_spawn(&r->proc, 0, command, canon)) {
        sb_puts(out, "job_start: the job process could not be "
                     "started on this machine.");
        return 1;
    }
    r->used = 1;
    r->id = g_next_job++;
    snprintf(r->origin, sizeof r->origin, "%s", origin ? origin : "");
    tether_console_ring_init(&r->ring, TETHER_CONSOLE_RING_CAP);
    r->started_ms = r->touched_ms = console_now_ms();
    r->exited = 0;
    r->exit_code = 0;
    snprintf(r->cwd, sizeof r->cwd, "%s", canon);
    tether_oneline(r->command, sizeof r->command, command,
                   sizeof r->command - 1);
    sb_printf(out, "job: j%ld\nstate: running\ncommand: %s\ncwd: %s\n",
              r->id, r->command,
              canon[0] ? canon : "(server working directory)");
    return 0;
}

static int tool_job_status(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    char id_text[32];
    long num = 0;
    if (!parse_id_or_explain(args, "job_status", "job", 1,
                             id_text, sizeof id_text, &num, out))
        return 1;
    char subject[64];
    snprintf(subject, sizeof subject, "job_status %s", id_text);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    console_housekeeping();
    ConsoleRec *r = find_or_explain("job_status", 1, num, id_text, out);
    if (!r) return 1;
    if (!own_or_explain(r, origin, "job_status", "job", id_text, out))
        return 1;
    long long now = console_now_ms();
    sb_printf(out, "job: %s\nstate: %s\ncommand: %s\norigin: %s\n"
                   "age_seconds: %lld\nbuffered_bytes: %zu\n"
                   "dropped_bytes: %llu\n",
              id_text, r->exited ? "exited" : "running", r->command,
              r->origin, (now - r->started_ms) / 1000, r->ring.len,
              r->ring.dropped_total);
    if (r->exited) sb_printf(out, "exit_code: %d\n", r->exit_code);
    if (r->cwd[0]) sb_printf(out, "cwd: %s\n", r->cwd);
    return 0;
}

static int tool_job_output(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    char id_text[32];
    long num = 0;
    if (!parse_id_or_explain(args, "job_output", "job", 1,
                             id_text, sizeof id_text, &num, out))
        return 1;
    char subject[64];
    snprintf(subject, sizeof subject, "job_output %s", id_text);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    console_housekeeping();
    ConsoleRec *r = find_or_explain("job_output", 1, num, id_text, out);
    if (!r) return 1;
    if (!own_or_explain(r, origin, "job_output", "job", id_text, out))
        return 1;
    grace_pump(r);
    sb_printf(out, "job: %s\nstate: %s\n", id_text,
              r->exited ? "exited" : "running");
    if (r->exited) sb_printf(out, "exit_code: %d\n", r->exit_code);
    emit_drain(r, out);
    return 0;
}

static int tool_job_kill(TetherConfig *cfg, const char *origin,
                         const Json *args, StrBuf *out,
                         char *summary, size_t summary_len) {
    char id_text[32];
    long num = 0;
    if (!parse_id_or_explain(args, "job_kill", "job", 1,
                             id_text, sizeof id_text, &num, out))
        return 1;
    char subject[64];
    snprintf(subject, sizeof subject, "job_kill %s", id_text);
    if (summary) snprintf(summary, summary_len, "%s", subject);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;
    console_housekeeping();
    ConsoleRec *r = find_or_explain("job_kill", 1, num, id_text, out);
    if (!r) return 1;
    if (!own_or_explain(r, origin, "job_kill", "job", id_text, out))
        return 1;
    if (r->exited) {
        sb_printf(out,
                  "job_kill: job %s had already exited (exit_code: "
                  "%d); nothing was killed. Its output remains "
                  "available via job_output.\n", id_text, r->exit_code);
        return 0;
    }
    proc_kill(&r->proc);
    int code = 1;
    proc_poll_exit(&r->proc, &code);
    r->exited = 1;
    r->exit_code = code;
    proc_pump(&r->proc, &r->ring); /* keep what it printed last */
    sb_printf(out, "job_kill: job %s terminated (exit_code: %d). "
                   "Output printed before the kill remains available "
                   "via job_output.\n", id_text, r->exit_code);
    return 0;
}

/* ---------------- registration + dispatch ---------------- */

const char TETHER_CONSOLE_TOOLS_JSON[] =
    TETHER_CONSOLE_TOOLS_JSON_LITERAL;

int tether_console_register(void) { return 9; }

static const char *const CONSOLE_TOOLS[] = {
    "shell_open", "shell_write", "shell_read", "shell_close",
    "shell_sessions", "job_start", "job_status", "job_output",
    "job_kill"
};

int tether_console_tool_call(TetherConfig *cfg, const char *origin,
                             const char *name, const Json *args,
                             StrBuf *out,
                             char *summary, size_t summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;
    int ours = 0;
    for (size_t i = 0; i < sizeof CONSOLE_TOOLS / sizeof CONSOLE_TOOLS[0];
         i++)
        if (strcmp(name, CONSOLE_TOOLS[i]) == 0) ours = 1;
    if (!ours) return -1;

    /* The kill switch terminates everything, checked here as
     * well as in dispatch (which normally refuses the whole
     * connection first): a console call that observes it leaves
     * no session or job running. */
    if (cfg && tether_kill_switch_engaged(cfg)) {
        tether_console_stop_all();
        if (summary) snprintf(summary, summary_len, "%s", name);
        sb_puts(out, "console: the kill switch (tether.stop) is "
                     "engaged; all shell sessions and jobs have "
                     "been terminated.");
        return 1;
    }

    if (strcmp(name, "shell_open") == 0)
        return tool_shell_open(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "shell_write") == 0)
        return tool_shell_write(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "shell_read") == 0)
        return tool_shell_read(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "shell_close") == 0)
        return tool_shell_close(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "shell_sessions") == 0)
        return tool_shell_sessions(cfg, origin, out, summary, summary_len);
    if (strcmp(name, "job_start") == 0)
        return tool_job_start(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "job_status") == 0)
        return tool_job_status(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "job_output") == 0)
        return tool_job_output(cfg, origin, args, out, summary, summary_len);
    if (strcmp(name, "job_kill") == 0)
        return tool_job_kill(cfg, origin, args, out, summary, summary_len);
    return -1;
}
