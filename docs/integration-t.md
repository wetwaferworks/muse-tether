# Phase 2 Area T: integration note (the full tool suite)

Crew T's first dispatch stopped at the execution-risk gate with
nothing written. This landing is the finisher crew's, on JD's
fresh plain-words go-ahead (Dec 13, 2026, 6:13 PM EST: "Yes, go
ahead and finish the tool suite"), implementing docs/PHASE2.md
section 3 as contracted.

## What landed

- `server/filetools.c` / `server/filetools.h`: list_dir,
  read_file, write_file, run_build. Every file tool runs confine
  first (tether_confine_path), gate second
  (tether_permission_check_from with the section 2.4 subject),
  then acts. write_file goes to a temporary sibling
  (`<path>.tether-tmp`) and renames over the target.
  run_build lives in filetools.c (the section 3.2 choice, stated
  here as required): it runs only names from the config's
  build.<name> table, through tether_run_shell, output capped at
  256 KiB.
- `server/screen.c` / `server/screen.h`: capture_screen. The gate
  is checked before any capture code. Windows: GDI virtual-screen
  capture, BGRA pixels, in-house PNG (stored DEFLATE blocks,
  filter 0, CRC32/Adler32 in-file) and base64, returned as the
  section 3.3 content array (text item first). Non-Windows: the
  honest unavailable answer, no pixels.
- `server/tools.c`: TETHER_TOOLS_JSON carries all nine tools with
  the gating, confinement, and caps stated in the descriptions;
  shell_exec migrated from the legacy wrapper to
  tether_permission_check_from (subject unchanged: the command
  itself; recorded requests now carry the origin as the fourth
  field, including stdio); machine_status appends the
  `listener: <status>` line via tether_listener_status, the line
  Area G's app code parses.
- Build wiring: build-check.sh, build.bat, and CMakeLists.txt
  compile filetools.c and screen.c; the Windows links gain
  gdi32/user32 for the capture path.
- `tests/smoke-tools.sh` (new, section 6): 28 checks, all passing
  on the bench: always-allow round trips, all four escape forms
  refused (../, absolute outside, in-root symlink pointing out,
  write escape), no-roots refusal, ask-first fail-closed with the
  five subjects recorded, grants passing exactly those calls, and
  capture_screen gated before its capture code and honestly
  unavailable after a grant.
- `tests/smoke.sh`: tools/list now checked for all nine tools,
  and machine_status for the listener line. `tests/build-check.sh`
  also runs smoke-tools and smoke-listener.

## Not claimed

Windows runtime of any of it (the MinGW cross-compile is the
bench's proof the Windows paths compile, including the GDI/PNG
capture); the Windows junction confinement case; a real
screenshot. All on the workstation list in PHASE2.md section 9.
