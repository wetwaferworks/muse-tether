# Muse Tether: The File Senses (Scout) — Integration Notes

Status: landed on branch `crew/scout`, pending the coordinator's
wiring below. The eight tools are implemented in
`server/filetools.c` (fragment surface declared in
`server/filetools.h`) and unit-tested by `tests/test_filetools.c`
(92 checks, wired into `tests/build-check.sh`). No other file in
the tree was changed by this crew: `server/tools.c`,
`server/dispatch.c`, and `server/systools.c` are untouched, so
until the wiring below is applied the tools are compiled and
tested but NOT reachable over the wire.

## 1. The tools

| Tool | Subject (gate) | Notes |
| --- | --- | --- |
| `search_files {path, query, glob?, case_sensitive?}` | `search_files <canon>` | Substring (default, case-insensitive) or glob-pattern search over text files under a directory. |
| `find_files {path, pattern?, case_sensitive?}` | `find_files <canon>` | Name-glob search over a tree; paths with sizes. |
| `tail_file {path, lines?, from_line?}` | `tail_file <canon>` | Last N lines via a streaming offset ring; or a from_line window. |
| `file_hash {path}` | `file_hash <canon>` | Streamed SHA-256 (server/sha256.c), any file size. |
| `file_info {path}` | `file_info <canon>` | Size, mtime (UTC), type, containing root. |
| `copy_file {path, destination, overwrite?}` | `copy_file <src> -> <dst>` | Staging sibling + rename; existing destination refused without `overwrite`. |
| `move_file {path, destination, overwrite?}` | `move_file <src> -> <dst>` | Rename; cross-volume falls back to copy-then-remove-original and says so. Directories are not moved across volumes, nor into their own subtree. |
| `make_dir {path, parents?}` | `make_dir <canon>` | One directory, or the missing chain with `parents`. |

Caps (hard, stated in the output whenever one cuts a result):
search scans at most 2000 files and 10000 visited entries,
returns at most 100 hits, 160 chars per excerpt, and skips
(counted in the output) binary files, files over 1 MiB, files
escaping the roots, and unreadable files. Find visits at most
20000 entries and returns at most 500 matches. Tree walks go at
most 32 levels deep. Tail returns at most 500 lines, each shown
to at most 2048 chars with a truncation marker.

Confinement: confine first, gate second, then act — the Phase 2
order, unchanged. Tree walks never descend into a symlinked
(reparse-point) directory, and `search_files` re-confines every
file before reading it, so a link planted inside the roots
cannot carry a read outside them. `make_dir` with `parents`
uses an ancestor confinement (`confine_for_create_or_explain`):
the longest existing ancestor is canonicalized and confined,
the missing tail is re-joined lexically, and a `.` or `..`
component in the missing tail is refused.

There is no delete tool, no delete flag, and no delete side
effect. The only removals in the implementation are the suite's
own `.tether-tmp` staging siblings after a failed copy (the
write_file discipline) and `move_file`'s cross-volume fallback
removing the original after its copy lands — the second half of
the move itself.

## 2. Wiring: server/tools.c (dispatch)

Add one routing block to `tether_tool_call`, alongside the
transfer/input/browser blocks (after the browser block, before
the final `return -1;`):

```c
    /* Operator's Toolkit (Scout): the file senses route to
     * filetools.c's fragment, which carries their confine/gate
     * behavior in the same shapes as the tools above. Journal
     * discipline differs per tool: search_files excerpts and
     * tail_file lines are file content, so those two results are
     * journaled as fact + size only, never mirrored; the other
     * six return audited fact lines (paths, sizes, hashes,
     * counts) and mirror like list_dir. */
    {
        int frc = tether_file_tool_call(cfg, origin, name, args,
                                        text_out, summary,
                                        summary_len);
        if (frc != -1) {
            if (strcmp(name, "search_files") == 0 ||
                strcmp(name, "tail_file") == 0)
                rsum_fact_size(result_summary, result_summary_len,
                               name, text_out);
            else
                rsum_mirror(result_summary, result_summary_len,
                            text_out);
            return frc;
        }
    }
```

`filetools.h` is already included by tools.c; no new include is
needed. No systools.c or app/ changes are needed.

## 3. Wiring: server/dispatch.c (tools/list)

Splice `TETHER_FILE_TOOLS_JSON` into the served list after the
browser fragment, in the same style:

```c
            /* Operator's Toolkit (Scout): the file-senses
             * fragment ends the served array. */
            n = result.len;
            if (n && result.buf[n - 1] == ']') result.len--;
            sb_putc(&result, ',');
            sb_puts(&result, TETHER_FILE_TOOLS_JSON + 1);
```

dispatch.c will need `#include "filetools.h"` if it does not
already reach it through tools.h (it declares
`TETHER_FILE_TOOLS_JSON`).

## 4. What the coordinator should verify after wiring

- `tests/build-check.sh` still passes end to end (it builds the
  fragment into every server binary already, since filetools.c
  is in the server source list; the new unit test section runs
  as part of it).
- A `tools/list` over stdio shows 8 more tools (search_files,
  find_files, tail_file, file_hash, file_info, copy_file,
  move_file, make_dir) after the browser tools.
- One ask-first round trip per tool class: a read-side tool
  (file_info), a content tool (search_files), and a write-side
  tool (copy_file) each refuse without a grant, record their
  subject, and pass with one.
