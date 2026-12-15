/* telemetry.h - Muse Tether telemetry tools (Operator's Toolkit
 * wave, statistics and census area; design in
 * docs/integration-telemetry.md).
 *
 * Five read-only tools give the operator a structured, gated
 * census of the workstation instead of free-form shell text:
 *   system_stats     {}              OS, uptime, CPU, memory,
 *                                    drives, network adapters,
 *                                    GPU (vendor tool when one
 *                                    honestly answers)
 *   top_processes    {by?, n?}       top processes by CPU or by
 *                                    working set
 *   disk_usage       {path}          size census of a directory
 *                                    tree inside the file roots
 *   toolchain_status {}              census of build tools on
 *                                    PATH, plus MSVC via vswhere
 *   list_services    {}              Windows services: name,
 *                                    state, start mode (read-only;
 *                                    Windows only)
 *
 * Read-only is the area's law: no tool here starts, stops,
 * installs, or changes anything. The only processes this area's
 * code spawns are short-timeout version probes (toolchain_status,
 * vswhere) and the GPU vendor query in system_stats.
 *
 * Honesty discipline: no output field carries a value the code
 * did not actually read. Where a platform offers no source (GPU
 * without a vendor tool, temperatures without an OS API), the
 * field says so plainly or is omitted entirely; nothing is
 * estimated, defaulted, or dressed up as data.
 *
 * Wiring: this file deliberately does NOT edit server/tools.c or
 * server/dispatch.c. tether_telemetry_register() and
 * TETHER_TELEMETRY_TOOLS_JSON are the registration surface;
 * docs/integration-telemetry.md carries the exact wiring
 * snippets for the coordinator. */
#ifndef MUSE_TETHER_TELEMETRY_H
#define MUSE_TETHER_TELEMETRY_H

#include "core.h"
#include "json.h"

/* Registration entry point for the coordinator's tools.c wiring.
 * Returns the number of telemetry tools (5). */
int tether_telemetry_register(void);

/* The tools/list fragment for the five telemetry tools: a JSON
 * array (same shape as TETHER_TOOLS_JSON). */
extern const char TETHER_TELEMETRY_TOOLS_JSON[];

/* Run one telemetry tool by name. Same contract as
 * tether_tool_call: 0 success, 1 error, -1 when the name is not
 * a telemetry tool. summary receives the one-line journal
 * summary (the gate subject, in this area's discipline). */
int tether_telemetry_tool_call(TetherConfig *cfg, const char *origin,
                               const char *name, const Json *args,
                               StrBuf *out,
                               char *summary, size_t summary_len);

/* ---------- pure helpers (natively unit-tested) ---------- */

/* One GPU as nvidia-smi reports it. util_percent is -1 when the
 * source printed [N/A]; the emitter then omits the util field
 * rather than inventing one. */
typedef struct {
    char name[128];
    long long vram_total_mb;
    long long vram_used_mb;
    long util_percent;
} TetherGpuInfo;

/* Parse `nvidia-smi --query-gpu=name,memory.total,memory.used,
 * utilization.gpu --format=csv,noheader,nounits` output: one
 * GPU per line, comma-separated. A line whose name or memory
 * figures do not parse cleanly is skipped whole (conservative:
 * a half-read GPU is not reported). Returns the number of GPUs
 * written to gpus (at most max_gpus). */
int tether_telemetry_parse_nvidia_smi(const char *text,
                                      TetherGpuInfo *gpus,
                                      int max_gpus);

/* One process row from a Linux /proc/<pid>/stat line. The comm
 * field sits in parentheses and may itself contain spaces and
 * parentheses; parsing anchors on the LAST ')'. */
typedef struct {
    long pid;
    char name[64];
    unsigned long long utime_ticks; /* field 14 */
    unsigned long long stime_ticks; /* field 15 */
} TetherProcStat;

/* Parse one /proc/<pid>/stat line. Returns 1 on success. */
int tether_telemetry_parse_proc_stat(const char *line,
                                     TetherProcStat *out);

/* The first line of text (a version probe's combined output),
 * trailing CR/LF and spaces trimmed, into out. Empty when the
 * text has no non-blank first line. */
void tether_telemetry_first_line(const char *text, char *out,
                                 size_t out_len);

/* Resolve a bare program name against the PATH environment
 * variable (on Windows, PATHEXT extensions are tried). On
 * success the full path is in out and 1 is returned. This reads
 * the process environment and the filesystem only; it runs
 * nothing. */
int tether_telemetry_find_on_path(const char *name, char *out,
                                  size_t out_len);

/* A bounded directory-tree census. */
typedef struct {
    unsigned long long total_bytes; /* regular files only */
    unsigned long long files;
    unsigned long long dirs;        /* includes the root itself */
    unsigned long long other;       /* symlinks, sockets, ... */
    int truncated;                  /* a cap stopped the walk */
    int hit_entry_cap;
    int hit_depth_cap;
} TetherDiskUsage;

/* Census the tree at path with the product caps (200000
 * entries, depth 64). Symlinks are never followed. Returns 1
 * when path was a readable directory and the census ran (a
 * truncated census is still a successful census; its totals are
 * a lower bound and the struct says so). */
int tether_telemetry_disk_walk(const char *path, TetherDiskUsage *out);

/* The same walk with explicit caps, so the bench tests can
 * prove the truncation flags on a small fixture tree. */
int tether_telemetry_disk_walk_capped(const char *path,
                                      unsigned long max_entries,
                                      int max_depth,
                                      TetherDiskUsage *out);

#endif /* MUSE_TETHER_TELEMETRY_H */
