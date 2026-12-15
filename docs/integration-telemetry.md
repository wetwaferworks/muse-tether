# Operator's Toolkit, telemetry: integration note (statistics and census)

Status: landed on crew/telemetry, December 14, 2026. Five
read-only tools in server/telemetry.c, registered as a per-area
fragment in server/browser.c's style. This note carries the
exact output contract, the honest limits, the bench results,
and the coordinator wiring (section 6). JD reviews the
returning code before any of it is treated as final.

## 1. What landed

| Tool | Gate subject | Platform |
|---|---|---|
| system_stats | `system_stats` | Windows + Linux |
| top_processes | `top_processes` | Windows + Linux |
| disk_usage | `disk_usage <canonical path>` | Windows + Linux |
| toolchain_status | `toolchain_status` | Windows + Linux |
| list_services | `list_services` | Windows only |

Read-only is the area's law: nothing here starts, stops,
installs, or reconfigures anything. The only processes this
area's code spawns are the bounded probes of sections 2.4 and
2.1 (nvidia-smi, `--version` runs, vswhere), each under a hard
timeout (2500 ms; 4000 ms for nvidia-smi). In ask-first mode
the gate is checked before any OS data is read or any probe
spawned, so an ungranted call costs the machine nothing but
the recorded request line.

## 2. Per-tool contract

### 2.1 system_stats

Plain-text `key: value` lines, in this order:

- `os:` — Windows `<major>.<minor>.<build>` read through
  RtlGetVersion (the real version, not the manifested one);
  on Linux `<sysname> <release> (<machine)` from uname.
- `uptime_seconds:`, `cpus:`.
- `cpu_load_percent: X.X (sampled over 250 ms)` — measured
  from two OS counter reads 250 ms apart (GetSystemTimes on
  Windows, /proc/stat on Linux), as a percent of total
  capacity. When sampling fails the field reads
  `(could not be sampled)` rather than carrying a stale or
  invented figure.
- `memory_total_mb:`, `memory_free_mb:` — physical total and
  available (GlobalMemoryStatusEx; /proc/meminfo MemTotal /
  MemAvailable on Linux, sysinfo as fallback).
- `drives:` then one line per fixed drive:
  `drive: <root>\ttotal_gb: X.X\tfree_gb: X.X`. Windows:
  GetLogicalDriveStrings filtered to DRIVE_FIXED. Linux:
  /proc/mounts minus bookkeeping types, deduplicated by
  device, statvfs figures.
- `network:` then per adapter with at least one address:
  `adapter: <name>` and indented `ipv4:` / `ipv6:` lines
  (GetAdaptersAddresses on Windows — this is where the
  Tailscale adapter and its 100.x address show; getifaddrs
  on Linux).
- GPU: one block per GPU nvidia-smi reports —
  `gpu: <name>`, `gpu_vram_total_mb:`, `gpu_vram_used_mb:`,
  and `gpu_util_percent:` unless the tool printed [N/A] for
  utilization, in which case the util line is omitted. When
  nvidia-smi is not on PATH, or runs but yields nothing
  parseable, the section is a single line:
  `gpu: not available (...)` naming which of those happened.
  No other vendor's tool is probed and nothing is estimated.
- Temperatures: **the field does not exist.** Neither
  platform offers temperatures through an OS API without a
  vendor driver, so the snapshot omits them entirely rather
  than dressing a guess as a reading.

### 2.2 top_processes

Arguments: `by` ("cpu" default, or "memory"), `n` (default
10, clamped 1..50). Two samples 250 ms apart; a process must
appear in both to be listed (a process born mid-sample has
no honest CPU figure yet).

Output: `by: cpu|memory`, `count:`, then rows
`pid: N\tcpu_percent: X.X\tworking_set_mb: Y.Y\t<name>`.
cpu_percent is percent of TOTAL CPU capacity across all
cores on both platforms (a saturated single thread on 8
cores reads 12.5), so figures compare between machines.
On Windows, a process whose working set the OS refuses to
share (protected processes) prints
`working_set_mb: (unreadable)` and sorts as zero in the
memory list; it is never assigned a figure. Windows rows
match across samples on pid AND creation time, so a reused
pid is never credited with a dead process's CPU time.

### 2.3 disk_usage

Argument: `path` (required). Order of operations is
filetools' section 3.1: confine against the file_root
entries first (no roots, or outside the roots, refuses
before the gate), then the gate under
`disk_usage <canonical path>`, then the walk.

Output: `path:`, `total_bytes:` (regular files only),
`files:`, `dirs:` (including the root itself), `other:`
(symlinks and everything else — links are never followed),
`truncated: yes|no`. The walk is bounded at 200000 visited
entries and depth 64; when a cap stops it, `truncated: yes`
is followed by a `note:` line naming the cap(s) hit and
stating the totals are a lower bound.

### 2.4 toolchain_status

For each of git, cmake, gcc, g++, clang, clang++, python,
python3, node, ninja, make, x86_64-w64-mingw32-gcc,
x86_64-w64-mingw32-g++, i686-w64-mingw32-gcc,
i686-w64-mingw32-g++: a block of

```
tool: <name>
found: yes|no
path: <resolved absolute path>          (when found)
version: <first line of --version>      (when the probe read one)
```

`found` is a statement about the server process's PATH,
resolved by hand (PATHEXT extensions on Windows). The
version probe runs the resolved program with `--version`
under a 2500 ms hard timeout; a probe that times out,
fails to start, or prints nothing reports exactly that in
the version field (`(probe timed out)` and friends) — those
are facts about the probe, never dressed as a version.

MSVC closes the census:

```
tool: msvc
found: yes|no
path: <installation path>               (when found)
version: <installationVersion>          (when vswhere printed it)
```

Detection is vswhere only: its standard location under
Program Files (x86), else PATH. The query carries
`-requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64`,
so `found: yes` means an installation WITH the C++ tools,
not a bare installer remnant. Without vswhere the block
says detection was not possible; off Windows it says
vswhere is a Windows tool. There is no registry scraping
and no path guessing beyond this.

### 2.5 list_services

Windows only; off Windows it answers `unavailable on this
machine` in systools' shape, after the gate. Output:
`services:`, one line per service
`name: <name>\tstate: <state>\tstart: <start mode>`, then
`count:`. States are the SCM's words (stopped, running,
paused, and the pending forms); start modes are boot,
system, auto, demand, disabled. Start mode is read per
service from its configuration (QueryServiceConfig,
read-only); a service whose configuration cannot be read
prints `start: (unreadable)`. The tool opens the SCM with
enumerate rights only and never opens a service with more
than query rights: it cannot start, stop, or reconfigure
anything.

## 3. Design notes

- **One file, browser-style.** systools.c keeps F-09/F-10;
  the census lives in server/telemetry.c/h with
  `TETHER_TELEMETRY_TOOLS_JSON`, `tether_telemetry_register()`
  (returns 5), and `tether_telemetry_tool_call()` under the
  same 0/1/-1 contract as the browser area.
- **Parsers are pure and fixture-tested.** The nvidia-smi
  CSV parser skips any line it cannot read whole; the
  /proc stat parser anchors comm on the last ')'.
- **Sampling is inside the call.** system_stats and
  top_processes each take ~250 ms by design; that is the
  price of a measured (not instantaneous, not fabricated)
  CPU figure, and the tool descriptions say so.

## 4. Bench results

tests/test_telemetry.c, 66 checks, 0 failures: parser
fixtures (nvidia-smi single/multi/[N/A]/garbage; proc stat
with a parenthesized comm; version first lines), PATH
resolution against a fixture dir, the disk walker against a
fixture tree (totals, symlink-as-other, both caps), the tool
layer in always-allow against the bench's real /proc
(system_stats sections, top_processes both sort orders,
toolchain_status finding the bench's git with its real
version line, disk_usage fixture totals and confinement
refusals, list_services' honest unavailable), and ask-first
fail-closed for all five tools with the recorded subjects
checked in permission-requests.log.

tests/build-check.sh run to completion on the final tree:
see the crew report for the observed final line and counts.
The Windows halves are cross-compiled warning-clean there.

## 5. Workstation list (reported, never assumed)

Only JD's workstation can prove: the Windows system_stats
(RtlGetVersion line, GetSystemTimes load, fixed-drive and
adapter lists with the live Tailscale adapter), the Windows
top_processes (toolhelp + GetProcessTimes + working sets,
including the protected-process `(unreadable)` path), a real
GPU block from the workstation's nvidia-smi, list_services
against the real SCM, and toolchain_status against the
workstation's actual PATH (including vswhere if Visual
Studio is installed). The bench proves the parsers, the
POSIX paths, the gate, and the confinement; the Windows
runtime behavior is compiled and reviewed, not executed.

## 6. Coordinator wiring (exact snippets)

This crew did not edit server/tools.c or server/dispatch.c.
Two splices land the area, in the established fragment
pattern:

server/tools.c — add the include with the other area
includes:

```c
#include "telemetry.h"
```

In tether_tool_call, after the browser block and before the
final `return -1;`:

```c
    /* Operator's Toolkit (telemetry area): the statistics
     * and census tools route to telemetry.c, which carries
     * their gate subjects and, for disk_usage, the file-root
     * confinement. Their result texts are audited fact lines
     * (figures read from the OS, resolved paths, counts), so
     * mirroring the one-lined result is safe. */
    {
        int tlc = tether_telemetry_tool_call(cfg, origin, name,
                                             args, text_out,
                                             summary, summary_len);
        if (tlc != -1) {
            rsum_mirror(result_summary, result_summary_len,
                        text_out);
            return tlc;
        }
    }
```

server/dispatch.c — add the include, and in the tools/list
handler, after the browser fragment splice (the telemetry
fragment then ends the served array):

```c
#include "telemetry.h"
```

```c
            /* Operator's Toolkit (telemetry area): splice the
             * telemetry fragment the same way. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_TELEMETRY_TOOLS_JSON + 1);
```

No tools.c JSON changes are needed: the five tools'
descriptions and schemas live in the fragment.

## 7. Build wiring this crew did apply

Build files are not tools.c/dispatch.c, and without these
the area does not compile into the product at all, so they
landed with the crew and are listed here for review:

- CMakeLists.txt: `server/telemetry.c` joins the
  tether-server sources; `advapi32` joins its Windows link
  libraries (the SCM calls in list_services).
- tests/build-check.sh: telemetry.c joins the native and
  MinGW server builds (the cross line also gains
  -ladvapi32), the test_tools_json build, and a new
  test_telemetry section.
- tests/test_tools_json.c: the telemetry fragment is
  checked with the other fragments (parses, 5 named tools).
