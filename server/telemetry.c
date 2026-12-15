/* telemetry.c - see telemetry.h and docs/integration-telemetry.md.
 *
 * Order of operations follows the house discipline: for
 * disk_usage, confine first (filetools' shape), then the gate,
 * then the walk; for the other tools, build the gate subject,
 * check the gate, then read. In ask-first mode an ungranted call
 * is refused before any OS data is read, any adapter enumerated,
 * or any probe process spawned.
 *
 * Platform split: Windows carries the workstation
 * implementations (system APIs, toolhelp, the service control
 * manager, GetAdaptersAddresses); POSIX carries the bench
 * implementations (/proc, getifaddrs, setmntent) so the tools
 * are honestly testable here. list_services is the exception: it
 * is Windows-only and answers unavailable elsewhere, after the
 * gate, in systools' shape. */
#ifndef _WIN32
#define _GNU_SOURCE /* getifaddrs, get_nprocs, setmntent under -std=c17 */
#endif
#include "telemetry.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#else
#include <dirent.h>
#include <mntent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <sys/sysinfo.h>
#include <sys/statvfs.h>
#endif
#endif

#define STATS_SAMPLE_MS 250       /* CPU sampling window */
#define PROBE_TIMEOUT_MS 2500     /* version probes: hard bound */
#define GPU_PROBE_TIMEOUT_MS 4000 /* nvidia-smi: hard bound */
#define TOP_MAX 50
#define WALK_MAX_ENTRIES 200000UL
#define WALK_MAX_DEPTH 64

/* Run the generalized gate for a subject. On refusal the standard
 * permission text is in out and 0 is returned (filetools' shape). */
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

#ifndef _WIN32
static int unavailable(StrBuf *out, const char *tool) {
    sb_printf(out,
              "%s: unavailable on this machine (no Windows desktop "
              "session). This tool works against the Windows desktop "
              "on the workstation; this machine has none, and no "
              "result was fabricated.", tool);
    return 1;
}
#endif /* !_WIN32 */

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* ---------------- pure helpers ---------------- */

void tether_telemetry_first_line(const char *text, char *out,
                                 size_t out_len) {
    if (!out || out_len == 0) return;
    out[0] = '\0';
    if (!text) return;
    /* Skip leading blank lines: a probe that prints a banner
     * newline before its version still yields its version. */
    const char *p = text;
    while (*p == '\n' || *p == '\r') p++;
    size_t n = 0;
    while (p[n] && p[n] != '\n' && p[n] != '\r' && n + 1 < out_len) {
        out[n] = p[n];
        n++;
    }
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) {
        n--;
        out[n] = '\0';
    }
}

/* Trim leading/trailing spaces and tabs in place; returns a
 * pointer into s. */
static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n')) {
        n--;
        s[n] = '\0';
    }
    return s;
}

/* Parse a whole field as a non-negative integer: every character
 * must be a digit (after the caller's trim). Returns 1 and the
 * value on success; "[N/A]" and anything else fails. A field
 * too large for the value fails too, rather than wrapping into
 * a plausible-looking wrong figure the caller would print as
 * fact. */
static int parse_uint_field(const char *s, long long *out) {
    if (!s || !*s) return 0;
    long long v = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        int d = *p - '0';
        if (v > (LLONG_MAX - d) / 10) return 0; /* would overflow */
        v = v * 10 + d;
    }
    *out = v;
    return 1;
}

int tether_telemetry_parse_nvidia_smi(const char *text,
                                      TetherGpuInfo *gpus,
                                      int max_gpus) {
    if (!text || !gpus || max_gpus <= 0) return 0;
    int count = 0;
    const char *p = text;
    while (*p && count < max_gpus) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        p = eol ? eol + 1 : p + strlen(p);

        /* Split into exactly the four queried fields. The GPU
         * name is field 0; a name containing a comma would break
         * the field count and the line is skipped, which is the
         * conservative outcome. */
        char *fields[4];
        int nf = 0;
        char *cur = line;
        for (;;) {
            if (nf >= 4) { nf = 5; break; }
            fields[nf++] = cur;
            char *comma = strchr(cur, ',');
            if (!comma) break;
            *comma = '\0';
            cur = comma + 1;
        }
        if (nf != 4) continue;
        char *name = trim(fields[0]);
        long long total = 0, used = 0, util = 0;
        if (!*name) continue;
        if (!parse_uint_field(trim(fields[1]), &total)) continue;
        if (!parse_uint_field(trim(fields[2]), &used)) continue;
        TetherGpuInfo *g = &gpus[count];
        memset(g, 0, sizeof *g);
        size_t nl = strlen(name);
        if (nl >= sizeof g->name) nl = sizeof g->name - 1;
        memcpy(g->name, name, nl);
        g->name[nl] = '\0';
        g->vram_total_mb = total;
        g->vram_used_mb = used;
        /* Utilization may honestly be [N/A] on a virtual GPU;
         * the memory figures are the load-bearing ones, so a
         * non-numeric util omits the field instead of sinking
         * the whole line. */
        g->util_percent = parse_uint_field(trim(fields[3]), &util)
                              ? (long)util : -1;
        count++;
    }
    return count;
}

int tether_telemetry_parse_proc_stat(const char *line,
                                     TetherProcStat *out) {
    if (!line || !out) return 0;
    const char *lp = strchr(line, '(');
    const char *rp = strrchr(line, ')');
    if (!lp || !rp || rp < lp) return 0;
    char pidbuf[32];
    size_t plen = (size_t)(lp - line);
    if (plen == 0 || plen >= sizeof pidbuf) return 0;
    memcpy(pidbuf, line, plen);
    pidbuf[plen] = '\0';
    char *end = NULL;
    long pid = strtol(trim(pidbuf), &end, 10);
    if (!end || *end) return 0;

    memset(out, 0, sizeof *out);
    out->pid = pid;
    size_t nl = (size_t)(rp - lp - 1);
    if (nl >= sizeof out->name) nl = sizeof out->name - 1;
    memcpy(out->name, lp + 1, nl);
    out->name[nl] = '\0';

    /* Tokens after ')': field 3 (state) is token 0, so utime
     * (field 14) is token 11 and stime (field 15) is token 12. */
    const char *p = rp + 1;
    int token = 0;
    unsigned long long utime = 0, stime = 0;
    while (*p && token <= 12) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
        if (token == 11 || token == 12) {
            char num[32];
            size_t tl = (size_t)(p - start);
            if (tl >= sizeof num) return 0;
            memcpy(num, start, tl);
            num[tl] = '\0';
            char *e2 = NULL;
            unsigned long long v = strtoull(num, &e2, 10);
            if (!e2 || *e2) return 0;
            if (token == 11) utime = v; else stime = v;
        }
        token++;
    }
    if (token <= 12) return 0;
    out->utime_ticks = utime;
    out->stime_ticks = stime;
    return 1;
}

/* ---------------- PATH resolution ---------------- */

#ifdef _WIN32
static int win_file_exists(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES &&
           !(a & FILE_ATTRIBUTE_DIRECTORY);
}
#endif

int tether_telemetry_find_on_path(const char *name, char *out,
                                  size_t out_len) {
    if (!name || !*name || !out || out_len == 0) return 0;
    /* A name with a path separator is not resolved here; the
     * census is about PATH lookup of bare program names. */
    if (strchr(name, '/') || strchr(name, '\\')) return 0;
    const char *path_env = getenv("PATH");
    if (!path_env || !*path_env) return 0;
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    /* Candidate suffixes: on Windows the bare name (covers a
     * name that already carries its extension), then each
     * PATHEXT extension. On POSIX just the bare name. */
    char exts[16][16];
    int n_exts = 0;
#ifdef _WIN32
    snprintf(exts[n_exts++], 16, "%s", "");
    const char *pathext = getenv("PATHEXT");
    if (!pathext || !*pathext) pathext = ".COM;.EXE;.BAT;.CMD";
    {
        /* Split PATHEXT on ';' by hand (strtok_s is not in
         * every MinGW flavor). */
        const char *p = pathext;
        while (*p && n_exts < 16) {
            const char *semi = strchr(p, ';');
            size_t tl = semi ? (size_t)(semi - p) : strlen(p);
            if (tl > 0 && tl < 16) {
                memcpy(exts[n_exts], p, tl);
                exts[n_exts][tl] = '\0';
                n_exts++;
            }
            if (!semi) break;
            p = semi + 1;
        }
    }
#else
    snprintf(exts[n_exts++], 16, "%s", "");
#endif
    const char *p = path_env;
    for (;;) {
        const char *end = strchr(p, sep);
        size_t dlen = end ? (size_t)(end - p) : strlen(p);
        if (dlen > 0 && dlen < TETHER_PATH_MAX) {
            char dir[TETHER_PATH_MAX];
            memcpy(dir, p, dlen);
            dir[dlen] = '\0';
            for (int e = 0; e < n_exts; e++) {
                char cand[TETHER_PATH_MAX + 64];
#ifdef _WIN32
                int n = snprintf(cand, sizeof cand, "%s\\%s%s",
                                 dir, name, exts[e]);
#else
                int n = snprintf(cand, sizeof cand, "%s/%s%s",
                                 dir, name, exts[e]);
#endif
                if (n < 0 || (size_t)n >= sizeof cand) continue;
#ifdef _WIN32
                if (win_file_exists(cand)) {
                    snprintf(out, out_len, "%s", cand);
                    return 1;
                }
#else
                struct stat st;
                if (stat(cand, &st) == 0 && S_ISREG(st.st_mode) &&
                    access(cand, X_OK) == 0) {
                    snprintf(out, out_len, "%s", cand);
                    return 1;
                }
#endif
            }
        }
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

/* ---------------- disk walk ---------------- */

typedef struct {
    TetherDiskUsage u;
    unsigned long visited;
    unsigned long max_entries;
    int max_depth;
    int stop; /* a cap fired: unwind without counting further */
} WalkState;

static void walk_dir(WalkState *ws, const char *path, int depth);

#ifdef _WIN32
static void walk_dir(WalkState *ws, const char *path, int depth) {
    char pattern[TETHER_PATH_MAX + 8];
    if (snprintf(pattern, sizeof pattern, "%s\\*", path)
            >= (int)sizeof pattern)
        return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (ws->stop) break;
        if (strcmp(fd.cFileName, ".") == 0 ||
            strcmp(fd.cFileName, "..") == 0)
            continue;
        if (++ws->visited > ws->max_entries) {
            ws->u.truncated = 1;
            ws->u.hit_entry_cap = 1;
            ws->stop = 1;
            break;
        }
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int is_link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        unsigned long long size =
            ((unsigned long long)fd.nFileSizeHigh << 32) |
            (unsigned long long)fd.nFileSizeLow;
        if (is_link) {
            /* Never followed. A linked directory counts as a
             * directory seen; any other link counts as other,
             * like its POSIX counterpart. */
            if (is_dir) ws->u.dirs++;
            else ws->u.other++;
            continue;
        }
        if (is_dir) {
            ws->u.dirs++;
            if (depth + 1 > ws->max_depth) {
                ws->u.truncated = 1;
                ws->u.hit_depth_cap = 1;
                continue;
            }
            char child[TETHER_PATH_MAX + 512];
            if (snprintf(child, sizeof child, "%s\\%s", path,
                         fd.cFileName) >= (int)sizeof child)
                continue;
            walk_dir(ws, child, depth + 1);
        } else {
            /* Not a directory and not a link (both handled
             * above): a file, whatever its attribute bits. */
            ws->u.files++;
            ws->u.total_bytes += size;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
#else
static void walk_dir(WalkState *ws, const char *path, int depth) {
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (ws->stop) break;
        if (strcmp(de->d_name, ".") == 0 ||
            strcmp(de->d_name, "..") == 0)
            continue;
        if (++ws->visited > ws->max_entries) {
            ws->u.truncated = 1;
            ws->u.hit_entry_cap = 1;
            ws->stop = 1;
            break;
        }
        char child[TETHER_PATH_MAX + 512];
        if (snprintf(child, sizeof child, "%s/%s", path, de->d_name)
                >= (int)sizeof child)
            continue;
        struct stat st;
        if (lstat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            ws->u.dirs++;
            if (depth + 1 > ws->max_depth) {
                ws->u.truncated = 1;
                ws->u.hit_depth_cap = 1;
                continue;
            }
            walk_dir(ws, child, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            ws->u.files++;
            ws->u.total_bytes += (unsigned long long)st.st_size;
        } else {
            ws->u.other++;
        }
    }
    closedir(d);
}
#endif

int tether_telemetry_disk_walk_capped(const char *path,
                                      unsigned long max_entries,
                                      int max_depth,
                                      TetherDiskUsage *out) {
    if (!path || !out) return 0;
    memset(out, 0, sizeof *out);
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES ||
        !(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return 0;
#else
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
#endif
    WalkState ws;
    memset(&ws, 0, sizeof ws);
    ws.max_entries = max_entries;
    ws.max_depth = max_depth;
    ws.u.dirs = 1; /* the root itself */
    ws.visited = 1;
    walk_dir(&ws, path, 0);
    *out = ws.u;
    return 1;
}

int tether_telemetry_disk_walk(const char *path, TetherDiskUsage *out) {
    return tether_telemetry_disk_walk_capped(path, WALK_MAX_ENTRIES,
                                             WALK_MAX_DEPTH, out);
}

/* ---------------- system_stats ---------------- */

/* The GPU section: the only subprocess system_stats spawns.
 * nvidia-smi is the vendor tool the charter names; when it is
 * absent, or present but unreadable, the section says so in
 * words instead of offering a guess. Other vendors' tools are
 * not probed: a section that cannot be read is not estimated. */
static void emit_gpu_section(StrBuf *out) {
    char smi[TETHER_PATH_MAX];
    if (!tether_telemetry_find_on_path("nvidia-smi", smi, sizeof smi)) {
        sb_puts(out, "gpu: not available (no vendor GPU tool "
                     "found on PATH)\n");
        return;
    }
    char buf[8192];
    int truncated = 0;
    const char *argv[] = {
        smi,
        "--query-gpu=name,memory.total,memory.used,utilization.gpu",
        "--format=csv,noheader,nounits", NULL
    };
    int code = tether_run_argv(argv, GPU_PROBE_TIMEOUT_MS, buf,
                               sizeof buf, &truncated);
    TetherGpuInfo gpus[8];
    int n = (code == 0)
                ? tether_telemetry_parse_nvidia_smi(buf, gpus, 8)
                : 0;
    if (n <= 0) {
        sb_puts(out, "gpu: not available (nvidia-smi produced no "
                     "readable GPU data)\n");
        return;
    }
    for (int i = 0; i < n; i++) {
        sb_printf(out, "gpu: %s\n", gpus[i].name);
        sb_printf(out, "gpu_vram_total_mb: %lld\n",
                  gpus[i].vram_total_mb);
        sb_printf(out, "gpu_vram_used_mb: %lld\n",
                  gpus[i].vram_used_mb);
        if (gpus[i].util_percent >= 0)
            sb_printf(out, "gpu_util_percent: %ld\n",
                      gpus[i].util_percent);
    }
}

#ifdef _WIN32

static unsigned long long ft_to_u64(FILETIME ft) {
    return ((unsigned long long)ft.dwHighDateTime << 32) |
           (unsigned long long)ft.dwLowDateTime;
}

/* CPU load over the sampling window, as a percent of total
 * capacity. Returns 1 and the value on success. */
static int win_cpu_load(double *pct) {
    FILETIME idle1, kern1, user1, idle2, kern2, user2;
    if (!GetSystemTimes(&idle1, &kern1, &user1)) return 0;
    sleep_ms(STATS_SAMPLE_MS);
    if (!GetSystemTimes(&idle2, &kern2, &user2)) return 0;
    unsigned long long idle_d = ft_to_u64(idle2) - ft_to_u64(idle1);
    unsigned long long total_d = (ft_to_u64(kern2) + ft_to_u64(user2)) -
                                 (ft_to_u64(kern1) + ft_to_u64(user1));
    if (total_d == 0) return 0;
    *pct = 100.0 * (1.0 - (double)idle_d / (double)total_d);
    return 1;
}

static void win_os_line(StrBuf *out) {
    /* RtlGetVersion reports the real version; GetVersionEx
     * reports the manifested one. Loaded dynamically so the
     * binary needs no version.lib. */
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOEXW *);
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    RtlGetVersionFn rtl = ntdll
        ? (RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion")
        : NULL;
    OSVERSIONINFOEXW vi;
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    if (rtl && rtl(&vi) == 0) {
        sb_printf(out, "os: Windows %lu.%lu.%lu\n",
                  (unsigned long)vi.dwMajorVersion,
                  (unsigned long)vi.dwMinorVersion,
                  (unsigned long)vi.dwBuildNumber);
    } else {
        sb_puts(out, "os: Windows\n");
    }
}

static void win_drives(StrBuf *out) {
    char drives[512];
    DWORD n = GetLogicalDriveStringsA(sizeof drives, drives);
    sb_puts(out, "drives:\n");
    int count = 0;
    if (n > 0 && n <= sizeof drives) {
        for (const char *p = drives; *p; p += strlen(p) + 1) {
            if (GetDriveTypeA(p) != DRIVE_FIXED) continue;
            ULARGE_INTEGER free_avail, total, total_free;
            if (!GetDiskFreeSpaceExA(p, &free_avail, &total,
                                     &total_free))
                continue;
            sb_printf(out, "drive: %s\ttotal_gb: %.1f\tfree_gb: %.1f\n",
                      p,
                      (double)total.QuadPart / (1024.0 * 1024 * 1024),
                      (double)total_free.QuadPart /
                          (1024.0 * 1024 * 1024));
            count++;
        }
    }
    if (count == 0) sb_puts(out, "(no fixed drives reported)\n");
}

static void win_adapters(StrBuf *out) {
    sb_puts(out, "network:\n");
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                  GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES *addrs = NULL;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3 && rc == ERROR_BUFFER_OVERFLOW;
         attempt++) {
        IP_ADAPTER_ADDRESSES *next =
            (IP_ADAPTER_ADDRESSES *)realloc(addrs, size);
        if (!next) { free(addrs); addrs = NULL; break; }
        addrs = next;
        rc = GetAdaptersAddresses(AF_UNSPEC, flags, NULL, addrs,
                                  &size);
    }
    if (!addrs || rc != NO_ERROR) {
        sb_puts(out, "(adapter enumeration failed)\n");
        free(addrs);
        return;
    }
    int count = 0;
    for (IP_ADAPTER_ADDRESSES *a = addrs; a; a = a->Next) {
        if (!a->FirstUnicastAddress) continue;
        char friendly[256];
        if (WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1,
                                friendly, sizeof friendly,
                                NULL, NULL) <= 0)
            snprintf(friendly, sizeof friendly, "%s", a->AdapterName);
        sb_printf(out, "adapter: %s\n", friendly);
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress;
             u; u = u->Next) {
            char addr[128];
            DWORD alen = sizeof addr;
            if (WSAAddressToStringA(u->Address.lpSockaddr,
                                    u->Address.iSockaddrLength,
                                    NULL, addr, &alen) == 0) {
                int family = u->Address.lpSockaddr->sa_family;
                sb_printf(out, "  %s: %s\n",
                          family == AF_INET6 ? "ipv6" : "ipv4",
                          addr);
            }
        }
        count++;
    }
    if (count == 0) sb_puts(out, "(no adapters with addresses)\n");
    free(addrs);
}

static int tool_system_stats_win(TetherConfig *cfg, StrBuf *out) {
    (void)cfg;
    win_os_line(out);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    sb_printf(out, "uptime_seconds: %llu\n",
              (unsigned long long)(GetTickCount64() / 1000ULL));
    sb_printf(out, "cpus: %lu\n", (unsigned long)si.dwNumberOfProcessors);
    double load = 0;
    if (win_cpu_load(&load))
        sb_printf(out, "cpu_load_percent: %.1f (sampled over %d ms)\n",
                  load, STATS_SAMPLE_MS);
    else
        sb_puts(out, "cpu_load_percent: (could not be sampled)\n");
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        sb_printf(out, "memory_total_mb: %llu\n",
                  (unsigned long long)(ms.ullTotalPhys / (1024 * 1024)));
        sb_printf(out, "memory_free_mb: %llu\n",
                  (unsigned long long)(ms.ullAvailPhys / (1024 * 1024)));
    }
    win_drives(out);
    win_adapters(out);
    emit_gpu_section(out);
    return 0;
}

#else /* POSIX */

#ifdef __linux__
static int linux_cpu_sample(unsigned long long *idle,
                            unsigned long long *total) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return 0;
    char line[512];
    int ok = 0;
    if (fgets(line, sizeof line, f) &&
        strncmp(line, "cpu ", 4) == 0) {
        unsigned long long v[10];
        int got = sscanf(line + 4,
                         "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                         &v[0], &v[1], &v[2], &v[3], &v[4],
                         &v[5], &v[6], &v[7], &v[8], &v[9]);
        if (got >= 5) {
            unsigned long long t = 0;
            for (int i = 0; i < got; i++) t += v[i];
            *total = t;
            *idle = v[3] + (got >= 6 ? v[4] : 0); /* idle + iowait */
            ok = 1;
        }
    }
    fclose(f);
    return ok;
}

static void linux_memory(StrBuf *out) {
    /* /proc/meminfo: MemTotal is the physical total and
     * MemAvailable the kernel's own estimate of what a new
     * workload can take; those are the honest pair. */
    FILE *f = fopen("/proc/meminfo", "r");
    long long total_kb = -1, avail_kb = -1;
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            long long v = 0;
            if (sscanf(line, "MemTotal: %lld kB", &v) == 1)
                total_kb = v;
            else if (sscanf(line, "MemAvailable: %lld kB", &v) == 1)
                avail_kb = v;
            if (total_kb >= 0 && avail_kb >= 0) break;
        }
        fclose(f);
    }
    if (total_kb >= 0 && avail_kb >= 0) {
        sb_printf(out, "memory_total_mb: %lld\n", total_kb / 1024);
        sb_printf(out, "memory_free_mb: %lld\n", avail_kb / 1024);
        return;
    }
    struct sysinfo info;
    if (sysinfo(&info) == 0) {
        sb_printf(out, "memory_total_mb: %ld\n",
                  (long)(info.totalram * (unsigned long)info.mem_unit /
                         (1024 * 1024)));
        sb_printf(out, "memory_free_mb: %ld\n",
                  (long)(info.freeram * (unsigned long)info.mem_unit /
                         (1024 * 1024)));
    }
}

/* Filesystem types that are bookkeeping, not storage. Everything
 * else with a nonzero block count is a real volume for the
 * census; loop/snap squashfs mounts carry no blocks of their
 * own in the statvfs sense and fall out on the f_blocks check. */
static int fs_is_bookkeeping(const char *type) {
    static const char *const skip[] = {
        "proc", "sysfs", "devtmpfs", "devpts", "tmpfs", "cgroup",
        "cgroup2", "mqueue", "debugfs", "tracefs", "securityfs",
        "pstore", "bpf", "configfs", "fusectl", "hugetlbfs",
        "autofs", "binfmt_misc", "ramfs", "nsfs", "efivarfs",
        "squashfs", NULL
    };
    for (int i = 0; skip[i]; i++)
        if (strcmp(type, skip[i]) == 0) return 1;
    return 0;
}

static void linux_drives(StrBuf *out) {
    sb_puts(out, "drives:\n");
    FILE *mf = setmntent("/proc/mounts", "r");
    if (!mf) {
        sb_puts(out, "(mount table unavailable)\n");
        return;
    }
    unsigned long seen_devs[32];
    int nseen = 0, count = 0;
    struct mntent *me;
    while ((me = getmntent(mf)) != NULL && count < 32) {
        if (fs_is_bookkeeping(me->mnt_type)) continue;
        struct stat st;
        if (stat(me->mnt_dir, &st) != 0) continue;
        int dup = 0;
        for (int i = 0; i < nseen; i++)
            if (seen_devs[i] == (unsigned long)st.st_dev) dup = 1;
        if (dup) continue;
        struct statvfs vfs;
        if (statvfs(me->mnt_dir, &vfs) != 0 || vfs.f_blocks == 0)
            continue;
        if (nseen < 32) seen_devs[nseen++] = (unsigned long)st.st_dev;
        sb_printf(out, "drive: %s\ttotal_gb: %.1f\tfree_gb: %.1f\n",
                  me->mnt_dir,
                  (double)vfs.f_blocks * (double)vfs.f_frsize /
                      (1024.0 * 1024 * 1024),
                  (double)vfs.f_bavail * (double)vfs.f_frsize /
                      (1024.0 * 1024 * 1024));
        count++;
    }
    endmntent(mf);
    if (count == 0) sb_puts(out, "(no storage volumes reported)\n");
}

static void linux_adapters(StrBuf *out) {
    sb_puts(out, "network:\n");
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0 || !list) {
        sb_puts(out, "(adapter enumeration failed)\n");
        return;
    }
    /* Lazy headers: an interface is printed when its first
     * inet address shows, so address-less interfaces never
     * appear. Headers printed are tracked to avoid repeats. */
    char printed[64][64];
    int nprinted = 0, count = 0;
    for (struct ifaddrs *a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr) continue;
        int family = a->ifa_addr->sa_family;
        if (family != AF_INET && family != AF_INET6) continue;
        char addr[128];
        const void *src = NULL;
        if (family == AF_INET)
            src = &((struct sockaddr_in *)a->ifa_addr)->sin_addr;
        else
            src = &((struct sockaddr_in6 *)a->ifa_addr)->sin6_addr;
        if (!inet_ntop(family, src, addr, sizeof addr)) continue;
        int seen = 0;
        for (int i = 0; i < nprinted; i++)
            if (strcmp(printed[i], a->ifa_name) == 0) seen = 1;
        if (!seen) {
            if (nprinted < 64) {
                snprintf(printed[nprinted], 64, "%s", a->ifa_name);
                nprinted++;
            }
            sb_printf(out, "adapter: %s\n", a->ifa_name);
            count++;
        }
        sb_printf(out, "  %s: %s\n",
                  family == AF_INET6 ? "ipv6" : "ipv4", addr);
    }
    freeifaddrs(list);
    if (count == 0) sb_puts(out, "(no adapters with addresses)\n");
}
#endif /* __linux__ */

static int tool_system_stats_posix(TetherConfig *cfg, StrBuf *out) {
    (void)cfg;
#ifdef __linux__
    struct utsname un;
    if (uname(&un) == 0)
        sb_printf(out, "os: %s %s (%s)\n", un.sysname, un.release,
                  un.machine);
    else
        sb_puts(out, "os: Linux\n");
    struct sysinfo info;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (sysinfo(&info) == 0)
        sb_printf(out, "uptime_seconds: %ld\n", (long)info.uptime);
    if (cpus > 0) sb_printf(out, "cpus: %ld\n", cpus);
    unsigned long long idle1 = 0, total1 = 0, idle2 = 0, total2 = 0;
    if (linux_cpu_sample(&idle1, &total1)) {
        sleep_ms(STATS_SAMPLE_MS);
        if (linux_cpu_sample(&idle2, &total2) && total2 > total1) {
            double busy = 1.0 - (double)(idle2 - idle1) /
                                    (double)(total2 - total1);
            sb_printf(out,
                      "cpu_load_percent: %.1f (sampled over %d ms)\n",
                      busy * 100.0, STATS_SAMPLE_MS);
        } else {
            sb_puts(out, "cpu_load_percent: (could not be sampled)\n");
        }
    } else {
        sb_puts(out, "cpu_load_percent: (could not be sampled)\n");
    }
    linux_memory(out);
    linux_drives(out);
    linux_adapters(out);
    emit_gpu_section(out);
    return 0;
#else
    sb_puts(out, "system_stats: unavailable on this platform "
                 "(no statistics source compiled in).\n");
    return 1;
#endif
}
#endif /* _WIN32 */

static int tool_system_stats(TetherConfig *cfg, const char *origin,
                             StrBuf *out, char *summary,
                             size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "system_stats");
    if (!gate_or_explain(cfg, origin, "system_stats", out)) return 1;
#ifdef _WIN32
    return tool_system_stats_win(cfg, out);
#else
    return tool_system_stats_posix(cfg, out);
#endif
}

/* ---------------- top_processes ---------------- */

/* One sampled process. cpu_percent is percent of TOTAL CPU
 * capacity across all cores (a fully busy single-threaded
 * process on 8 cores reads 12.5), the same basis on both
 * platforms, so numbers are comparable between them. */
typedef struct {
    long pid;
    char name[64];
    double cpu_percent;
    unsigned long long ws_bytes;
    int ws_known; /* 0: the OS would not say; sorted as 0 and
                     printed as (unreadable), never as a figure */
} TopRow;

static int g_top_by_cpu; /* sort key for the qsort below */
static int top_cmp(const void *a, const void *b) {
    const TopRow *ra = (const TopRow *)a;
    const TopRow *rb = (const TopRow *)b;
    double ka = g_top_by_cpu ? ra->cpu_percent
                             : (double)ra->ws_bytes;
    double kb = g_top_by_cpu ? rb->cpu_percent
                             : (double)rb->ws_bytes;
    if (ka < kb) return 1;
    if (ka > kb) return -1;
    return (ra->pid > rb->pid) - (ra->pid < rb->pid);
}

static void emit_top(StrBuf *out, TopRow *rows, int n, int by_cpu,
                     int limit) {
    g_top_by_cpu = by_cpu;
    if (n > 1) qsort(rows, (size_t)n, sizeof *rows, top_cmp);
    int shown = n < limit ? n : limit;
    sb_printf(out, "by: %s\n", by_cpu ? "cpu" : "memory");
    sb_printf(out, "count: %d\n", shown);
    for (int i = 0; i < shown; i++) {
        sb_printf(out, "pid: %ld\tcpu_percent: %.1f\t",
                  rows[i].pid, rows[i].cpu_percent);
        if (rows[i].ws_known)
            sb_printf(out, "working_set_mb: %.1f\t",
                      (double)rows[i].ws_bytes / (1024.0 * 1024));
        else
            sb_puts(out, "working_set_mb: (unreadable)\t");
        sb_printf(out, "%s\n", rows[i].name);
    }
}

#ifndef _WIN32
#ifdef __linux__
typedef struct {
    TetherProcStat ps;
    unsigned long long rss_bytes;
} ProcSnap;

static int read_proc_snaps(ProcSnap *snaps, int max_snaps) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < max_snaps) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char path[300];
        snprintf(path, sizeof path, "/proc/%s/stat", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char line[1024];
        char *got = fgets(line, sizeof line, f);
        fclose(f);
        if (!got) continue;
        TetherProcStat ps;
        if (!tether_telemetry_parse_proc_stat(line, &ps)) continue;
        unsigned long long rss = 0;
        snprintf(path, sizeof path, "/proc/%s/statm", de->d_name);
        f = fopen(path, "r");
        if (f) {
            long size_pages = 0, resident_pages = 0;
            if (fscanf(f, "%ld %ld", &size_pages, &resident_pages) == 2 &&
                resident_pages > 0)
                rss = (unsigned long long)resident_pages *
                      (unsigned long long)page;
            fclose(f);
        }
        snaps[n].ps = ps;
        snaps[n].rss_bytes = rss;
        n++;
    }
    closedir(d);
    return n;
}

static int tool_top_processes_posix(StrBuf *out, int by_cpu,
                                    int limit) {
    enum { MAX_SNAPS = 4096 };
    ProcSnap *s1 = (ProcSnap *)malloc(sizeof(ProcSnap) * MAX_SNAPS);
    ProcSnap *s2 = (ProcSnap *)malloc(sizeof(ProcSnap) * MAX_SNAPS);
    TopRow *rows = (TopRow *)malloc(sizeof(TopRow) * MAX_SNAPS);
    if (!s1 || !s2 || !rows) {
        free(s1); free(s2); free(rows);
        sb_puts(out, "top_processes: out of memory.\n");
        return 1;
    }
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (cpus <= 0) cpus = 1;
    int n1 = read_proc_snaps(s1, MAX_SNAPS);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    sleep_ms(STATS_SAMPLE_MS);
    int n2 = read_proc_snaps(s2, MAX_SNAPS);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double wall = (double)(t1.tv_sec - t0.tv_sec) +
                  (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    int nrows = 0;
    for (int i = 0; i < n2; i++) {
        for (int j = 0; j < n1; j++) {
            if (s1[j].ps.pid != s2[i].ps.pid) continue;
            unsigned long long d1 = s1[j].ps.utime_ticks +
                                    s1[j].ps.stime_ticks;
            unsigned long long d2 = s2[i].ps.utime_ticks +
                                    s2[i].ps.stime_ticks;
            TopRow *r = &rows[nrows++];
            r->pid = s2[i].ps.pid;
            snprintf(r->name, sizeof r->name, "%s", s2[i].ps.name);
            r->cpu_percent = wall > 0
                ? 100.0 * (double)(d2 - d1) /
                      ((double)hz * wall * (double)cpus)
                : 0.0;
            r->ws_bytes = s2[i].rss_bytes;
            r->ws_known = 1;
            break;
        }
    }
    free(s1); free(s2);
    emit_top(out, rows, nrows, by_cpu, limit);
    free(rows);
    return 0;
}
#endif /* __linux__ */
#endif /* !_WIN32 */

#ifdef _WIN32
typedef struct {
    DWORD pid;
    char name[64];
    unsigned long long ticks;    /* kernel + user, 100ns units */
    unsigned long long created;  /* creation time: pid-reuse key */
    unsigned long long ws_bytes;
    int ws_known;
} WinSnap;

static int win_snapshot(WinSnap *snaps, int max_snaps) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32 pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    int n = 0;
    if (Process32First(snap, &pe)) {
        do {
            if (n >= max_snaps) break;
            WinSnap *s = &snaps[n];
            memset(s, 0, sizeof *s);
            s->pid = pe.th32ProcessID;
            snprintf(s->name, sizeof s->name, "%s", pe.szExeFile);
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                   FALSE, pe.th32ProcessID);
            if (h) {
                FILETIME created, exited, kern, user;
                if (GetProcessTimes(h, &created, &exited, &kern,
                                    &user)) {
                    s->ticks = ft_to_u64(kern) + ft_to_u64(user);
                    s->created = ft_to_u64(created);
                }
                PROCESS_MEMORY_COUNTERS pmc;
                memset(&pmc, 0, sizeof pmc);
                pmc.cb = sizeof pmc;
                if (K32GetProcessMemoryInfo(h, &pmc, sizeof pmc)) {
                    s->ws_bytes =
                        (unsigned long long)pmc.WorkingSetSize;
                    s->ws_known = 1;
                }
                CloseHandle(h);
            }
            n++;
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return n;
}

static int tool_top_processes_win(StrBuf *out, int by_cpu,
                                  int limit) {
    enum { MAX_SNAPS = 4096 };
    WinSnap *s1 = (WinSnap *)malloc(sizeof(WinSnap) * MAX_SNAPS);
    WinSnap *s2 = (WinSnap *)malloc(sizeof(WinSnap) * MAX_SNAPS);
    TopRow *rows = (TopRow *)malloc(sizeof(TopRow) * MAX_SNAPS);
    if (!s1 || !s2 || !rows) {
        free(s1); free(s2); free(rows);
        sb_puts(out, "top_processes: out of memory.\n");
        return 1;
    }
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    long cpus = (long)si.dwNumberOfProcessors;
    if (cpus <= 0) cpus = 1;
    int n1 = win_snapshot(s1, MAX_SNAPS);
    ULONGLONG t0 = GetTickCount64();
    sleep_ms(STATS_SAMPLE_MS);
    int n2 = win_snapshot(s2, MAX_SNAPS);
    ULONGLONG t1 = GetTickCount64();
    double wall_units = (double)(t1 - t0) * 10000.0; /* ms -> 100ns */
    int nrows = 0;
    for (int i = 0; i < n2; i++) {
        for (int j = 0; j < n1; j++) {
            if (s1[j].pid != s2[i].pid ||
                s1[j].created != s2[i].created)
                continue;
            TopRow *r = &rows[nrows++];
            r->pid = (long)s2[i].pid;
            snprintf(r->name, sizeof r->name, "%s", s2[i].name);
            r->cpu_percent = wall_units > 0
                ? 100.0 * (double)(s2[i].ticks - s1[j].ticks) /
                      (wall_units * (double)cpus)
                : 0.0;
            r->ws_bytes = s2[i].ws_bytes;
            r->ws_known = s2[i].ws_known;
            break;
        }
    }
    free(s1); free(s2);
    emit_top(out, rows, nrows, by_cpu, limit);
    free(rows);
    return 0;
}
#endif /* _WIN32 */

static int tool_top_processes(TetherConfig *cfg, const char *origin,
                              const Json *args, StrBuf *out,
                              char *summary, size_t summary_len) {
    const char *by = json_get_string(args, "by", "cpu");
    int by_cpu;
    if (strcmp(by, "cpu") == 0) by_cpu = 1;
    else if (strcmp(by, "memory") == 0) by_cpu = 0;
    else {
        sb_printf(out, "top_processes: unknown 'by' value '%s' "
                       "(one of: cpu, memory).", by);
        return 1;
    }
    double nd = json_get_number(args, "n", 10);
    int limit = (int)nd;
    if (limit < 1) limit = 1;
    if (limit > TOP_MAX) limit = TOP_MAX;
    if (summary) snprintf(summary, summary_len, "top_processes");
    if (!gate_or_explain(cfg, origin, "top_processes", out)) return 1;
#ifdef _WIN32
    return tool_top_processes_win(out, by_cpu, limit);
#elif defined(__linux__)
    return tool_top_processes_posix(out, by_cpu, limit);
#else
    sb_puts(out, "top_processes: unavailable on this platform "
                 "(no process source compiled in).\n");
    return 1;
#endif
}

/* ---------------- disk_usage ---------------- */

static int tool_disk_usage(TetherConfig *cfg, const char *origin,
                           const Json *args, StrBuf *out,
                           char *summary, size_t summary_len) {
    /* Confine first, gate second, then walk (filetools 3.1). */
    const char *path = json_get_string(args, "path", NULL);
    if (!path || !*path) {
        sb_puts(out, "disk_usage: missing required argument 'path'.");
        return 1;
    }
    if (summary) tether_oneline(summary, summary_len, path, 160);
    if (cfg->file_root_count == 0) {
        sb_puts(out,
                  "disk_usage: no file roots are configured on this machine, so the "
                  "file tools refuse every call. The owner can add file_root "
                  "lines to tether.conf in the Muse Tether data directory.");
        return 1;
    }
    char canon[TETHER_PATH_MAX];
    if (!tether_confine_path(cfg, path, canon, sizeof canon)) {
        sb_printf(out,
                  "disk_usage: '%s' is outside the configured file roots. The file "
                  "tools may only touch paths inside a file_root from "
                  "tether.conf.", path);
        return 1;
    }
    if (summary) tether_oneline(summary, summary_len, canon, 160);
    char subject[TETHER_PATH_MAX + 32];
    snprintf(subject, sizeof subject, "disk_usage %s", canon);
    if (!gate_or_explain(cfg, origin, subject, out)) return 1;

    TetherDiskUsage u;
    if (!tether_telemetry_disk_walk(canon, &u)) {
        sb_printf(out, "disk_usage: '%s' is not a readable directory.",
                  canon);
        return 1;
    }
    sb_printf(out, "path: %s\n", canon);
    sb_printf(out, "total_bytes: %llu\n", u.total_bytes);
    sb_printf(out, "files: %llu\n", u.files);
    sb_printf(out, "dirs: %llu\n", u.dirs);
    sb_printf(out, "other: %llu\n", u.other);
    sb_printf(out, "truncated: %s\n", u.truncated ? "yes" : "no");
    if (u.truncated) {
        sb_puts(out, "note: the walk stopped at a cap (");
        int first = 1;
        if (u.hit_entry_cap) {
            sb_printf(out, "%lu entries", WALK_MAX_ENTRIES);
            first = 0;
        }
        if (u.hit_depth_cap) {
            sb_printf(out, "%sdepth %d", first ? "" : ", ",
                      WALK_MAX_DEPTH);
        }
        sb_puts(out, "); the totals are a lower bound.\n");
    }
    return 0;
}

/* ---------------- toolchain_status ---------------- */

/* The census list. Every entry is probed the same way: resolve
 * on PATH, then run the resolved program with --version under
 * a hard timeout. A tool that is not on PATH is "found: no";
 * that is a statement about PATH, and the docs say so. */
static const char *const TOOLCHAIN_NAMES[] = {
    "git", "cmake", "gcc", "g++", "clang", "clang++",
    "python", "python3", "node", "ninja", "make",
    "x86_64-w64-mingw32-gcc", "x86_64-w64-mingw32-g++",
    "i686-w64-mingw32-gcc", "i686-w64-mingw32-g++",
    NULL
};

static void probe_one_tool(StrBuf *out, const char *name) {
    char path[TETHER_PATH_MAX];
    sb_printf(out, "tool: %s\n", name);
    if (!tether_telemetry_find_on_path(name, path, sizeof path)) {
        sb_puts(out, "found: no\n");
        return;
    }
    sb_puts(out, "found: yes\n");
    sb_printf(out, "path: %s\n", path);
    char vbuf[4096];
    int truncated = 0;
    const char *argv[] = { path, "--version", NULL };
    int code = tether_run_argv(argv, PROBE_TIMEOUT_MS, vbuf,
                               sizeof vbuf, &truncated);
    if (code == -2) {
        sb_puts(out, "version: (probe timed out)\n");
    } else if (code == -1) {
        sb_puts(out, "version: (probe failed to start)\n");
    } else {
        char line[512];
        tether_telemetry_first_line(vbuf, line, sizeof line);
        if (!*line)
            sb_puts(out, "version: (probe printed no version line)\n");
        else
            sb_printf(out, "version: %s\n", line);
    }
}

static void probe_msvc(StrBuf *out) {
    sb_puts(out, "tool: msvc\n");
#ifndef _WIN32
    sb_puts(out, "found: no\n");
    sb_puts(out, "note: MSVC detection uses vswhere, a Windows "
                 "tool; this machine is not Windows.\n");
#else
    char vswhere[TETHER_PATH_MAX];
    int have = 0;
    const char *pf = getenv("ProgramFiles(x86)");
    if (pf && *pf) {
        if (snprintf(vswhere, sizeof vswhere,
                     "%s\\Microsoft Visual Studio\\Installer\\vswhere.exe",
                     pf) < (int)sizeof vswhere &&
            win_file_exists(vswhere))
            have = 1;
    }
    if (!have)
        have = tether_telemetry_find_on_path("vswhere", vswhere,
                                             sizeof vswhere);
    if (!have) {
        sb_puts(out, "found: no\n");
        sb_puts(out, "note: vswhere was not found at its standard "
                     "location or on PATH, so no MSVC detection "
                     "was possible.\n");
        return;
    }
    /* -requires keeps "found" honest: it means a Visual Studio
     * installation WITH the C++ tools component, not merely an
     * installer remnant. */
    char ipath[4096];
    int truncated = 0;
    const char *argv_path[] = {
        vswhere, "-latest", "-products", "*",
        "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
        "-property", "installationPath", NULL
    };
    int code = tether_run_argv(argv_path, PROBE_TIMEOUT_MS, ipath,
                               sizeof ipath, &truncated);
    char pline[TETHER_PATH_MAX];
    tether_telemetry_first_line(code == 0 ? ipath : "", pline,
                                sizeof pline);
    if (code != 0 || !*pline) {
        sb_puts(out, "found: no\n");
        sb_puts(out, "note: vswhere reports no Visual Studio "
                     "installation with the C++ tools component.\n");
        return;
    }
    sb_puts(out, "found: yes\n");
    sb_printf(out, "path: %s\n", pline);
    char iver[1024];
    const char *argv_ver[] = {
        vswhere, "-latest", "-products", "*",
        "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
        "-property", "installationVersion", NULL
    };
    code = tether_run_argv(argv_ver, PROBE_TIMEOUT_MS, iver,
                           sizeof iver, &truncated);
    char vline[256];
    tether_telemetry_first_line(code == 0 ? iver : "", vline,
                                sizeof vline);
    if (*vline)
        sb_printf(out, "version: %s\n", vline);
    else
        sb_puts(out, "version: (vswhere printed no installation "
                     "version)\n");
#endif
}

static int tool_toolchain_status(TetherConfig *cfg,
                                 const char *origin, StrBuf *out,
                                 char *summary, size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "toolchain_status");
    if (!gate_or_explain(cfg, origin, "toolchain_status", out))
        return 1;
    for (int i = 0; TOOLCHAIN_NAMES[i]; i++)
        probe_one_tool(out, TOOLCHAIN_NAMES[i]);
    probe_msvc(out);
    return 0;
}

/* ---------------- list_services (Windows only) ---------------- */

#ifdef _WIN32
static const char *service_state_name(DWORD state) {
    switch (state) {
        case SERVICE_STOPPED: return "stopped";
        case SERVICE_START_PENDING: return "start pending";
        case SERVICE_STOP_PENDING: return "stop pending";
        case SERVICE_RUNNING: return "running";
        case SERVICE_CONTINUE_PENDING: return "continue pending";
        case SERVICE_PAUSE_PENDING: return "pause pending";
        case SERVICE_PAUSED: return "paused";
        default: return "unknown";
    }
}

static const char *service_start_name(DWORD start) {
    switch (start) {
        case SERVICE_BOOT_START: return "boot";
        case SERVICE_SYSTEM_START: return "system";
        case SERVICE_AUTO_START: return "auto";
        case SERVICE_DEMAND_START: return "demand";
        case SERVICE_DISABLED: return "disabled";
        default: return "unknown";
    }
}

static int tool_list_services_win(StrBuf *out) {
    SC_HANDLE scm = OpenSCManagerA(NULL, NULL,
                                   SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) {
        sb_printf(out, "list_services: the service control manager "
                       "could not be opened (Windows error %lu).",
                  (unsigned long)GetLastError());
        return 1;
    }
    DWORD needed = 0, count = 0, resume = 0;
    EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32,
                          SERVICE_STATE_ALL, NULL, 0, &needed,
                          &count, &resume, NULL);
    if (needed == 0) {
        CloseServiceHandle(scm);
        sb_puts(out, "list_services: the service enumeration "
                     "reported no data.");
        return 1;
    }
    BYTE *buf = (BYTE *)malloc(needed);
    if (!buf) {
        CloseServiceHandle(scm);
        sb_puts(out, "list_services: out of memory.");
        return 1;
    }
    DWORD needed2 = needed;
    if (!EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO,
                               SERVICE_WIN32, SERVICE_STATE_ALL,
                               buf, needed2, &needed, &count,
                               &resume, NULL)) {
        sb_printf(out, "list_services: the service enumeration "
                       "failed (Windows error %lu).",
                  (unsigned long)GetLastError());
        free(buf);
        CloseServiceHandle(scm);
        return 1;
    }
    ENUM_SERVICE_STATUS_PROCESSA *svcs =
        (ENUM_SERVICE_STATUS_PROCESSA *)buf;
    sb_puts(out, "services:\n");
    for (DWORD i = 0; i < count; i++) {
        /* Start mode is not in the enumeration record; it is
         * read per service from its configuration, read-only.
         * When that read fails the field says so rather than
         * guessing. */
        char start_buf[32];
        SC_HANDLE svc = OpenServiceA(scm, svcs[i].lpServiceName,
                                     SERVICE_QUERY_CONFIG);
        int have_start = 0;
        if (svc) {
            DWORD cfg_needed = 0;
            QueryServiceConfigA(svc, NULL, 0, &cfg_needed);
            if (cfg_needed > 0) {
                QUERY_SERVICE_CONFIGA *qc =
                    (QUERY_SERVICE_CONFIGA *)malloc(cfg_needed);
                if (qc) {
                    if (QueryServiceConfigA(svc, qc, cfg_needed,
                                            &cfg_needed)) {
                        snprintf(start_buf, sizeof start_buf, "%s",
                                 service_start_name(qc->dwStartType));
                        have_start = 1;
                    }
                    free(qc);
                }
            }
            CloseServiceHandle(svc);
        }
        if (!have_start)
            snprintf(start_buf, sizeof start_buf, "(unreadable)");
        sb_printf(out, "name: %s\tstate: %s\tstart: %s\n",
                  svcs[i].lpServiceName,
                  service_state_name(
                      svcs[i].ServiceStatusProcess.dwCurrentState),
                  start_buf);
    }
    sb_printf(out, "count: %lu\n", (unsigned long)count);
    free(buf);
    CloseServiceHandle(scm);
    return 0;
}
#endif /* _WIN32 */

static int tool_list_services(TetherConfig *cfg, const char *origin,
                              StrBuf *out, char *summary,
                              size_t summary_len) {
    if (summary) snprintf(summary, summary_len, "list_services");
    if (!gate_or_explain(cfg, origin, "list_services", out)) return 1;
#ifndef _WIN32
    return unavailable(out, "list_services");
#else
    return tool_list_services_win(out);
#endif
}

/* ---------------- registration + dispatch ---------------- */

const char TETHER_TELEMETRY_TOOLS_JSON[] =
    "["
    "{\"name\":\"system_stats\","
    "\"description\":\"Report a rich read-only snapshot of this machine: OS and uptime, CPU count and current load (sampled over 250 ms), memory total and free, every fixed drive with total and free space, network adapters with their addresses, and GPU model, VRAM, and utilization where a vendor tool (nvidia-smi) honestly provides them; where no source exists the GPU section says not available, and no field is ever estimated. Governed by the permission model (gate subject 'system_stats').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"top_processes\","
    "\"description\":\"List the top processes by CPU or by working set (argument 'by': cpu or memory, default cpu; argument 'n': how many, default 10, max 50). CPU percent is percent of total CPU capacity across all cores, sampled over 250 ms. Each row reports pid, cpu_percent, working_set_mb, and name, whichever list is requested. Read-only. Governed by the permission model (gate subject 'top_processes').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"by\":{\"type\":\"string\",\"description\":\"Sort key: cpu or memory.\"},"
    "\"n\":{\"type\":\"number\",\"description\":\"How many processes to return (default 10, max 50).\"}"
    "}}},"
    "{\"name\":\"disk_usage\","
    "\"description\":\"Census a directory tree inside one of the configured file roots: total bytes of regular files, file count, directory count, and other-entry count. The walk is bounded (200000 entries, depth 64) and never follows symlinks; when a cap stops the walk the result says truncated and the totals are a lower bound. Governed by the permission model (gate subject 'disk_usage <path>') and confined to the file_root entries in tether.conf.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Directory path, inside a configured file root.\"}"
    "},\"required\":[\"path\"]}},"
    "{\"name\":\"toolchain_status\","
    "\"description\":\"Census the build tools on this machine: for each of git, cmake, gcc, g++, clang, clang++, python, python3, node, ninja, make, and the MinGW cross compilers, report whether it is found on PATH, its resolved path, and the first line of its --version output (probed under a hard timeout). MSVC is detected through vswhere and reported only when an installation with the C++ tools component is present. Read-only. Governed by the permission model (gate subject 'toolchain_status').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"list_services\","
    "\"description\":\"List Windows services with name, state, and start mode. Read-only: this tool never starts, stops, or reconfigures a service. Requires Windows; on a machine without it, it answers plainly that it is unavailable. Governed by the permission model (gate subject 'list_services').\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}"
    "]";

int tether_telemetry_register(void) { return 5; }

int tether_telemetry_tool_call(TetherConfig *cfg, const char *origin,
                               const char *name, const Json *args,
                               StrBuf *out,
                               char *summary, size_t summary_len) {
    if (summary && summary_len) summary[0] = '\0';
    if (!name) return -1;
    if (strcmp(name, "system_stats") == 0)
        return tool_system_stats(cfg, origin, out, summary,
                                 summary_len);
    if (strcmp(name, "top_processes") == 0)
        return tool_top_processes(cfg, origin, args, out, summary,
                                  summary_len);
    if (strcmp(name, "disk_usage") == 0)
        return tool_disk_usage(cfg, origin, args, out, summary,
                               summary_len);
    if (strcmp(name, "toolchain_status") == 0)
        return tool_toolchain_status(cfg, origin, out, summary,
                                     summary_len);
    if (strcmp(name, "list_services") == 0)
        return tool_list_services(cfg, origin, out, summary,
                                  summary_len);
    return -1;
}
