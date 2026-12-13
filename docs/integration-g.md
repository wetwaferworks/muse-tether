# Integration notes: Area G (Phase 2 app gates) for the coordinator

Branch: `phase2/g`, on main `5d0ba1a`. Files touched: `app/perms.c`,
`app/perms.h`, `tests/test_perms.c`, and this note. Nothing else;
`app/main.c` is the coordinator's pen and everything below is
written against it as it stands on `5d0ba1a` (Area E wiring already
landed there). No build-file changes are needed: no new sources,
no new libraries, and the native test command is unchanged:

```sh
gcc -std=c17 -Wall -Wextra -O2 -o build/test_perms \
    tests/test_perms.c app/perms.c server/core.c
```

Bench result on this branch: **139 checks, 0 failures** (was 94/0
before this area; +45 for the Phase 2 cases). `tests/build-check.sh`
stays green whole (see the branch's final verification).

## 1. What changed in the model (no signature changes)

`MtPermEntry` gains two additive fields; every existing field and
function signature is unchanged, and `main.c` compiles against the
header as-is:

- `char origin[PERMS_ORIGIN_BUF]` — the connection the call arrived
  on: `"stdio"` or `"tailnet"`.
- `char tool_class[PERMS_CLASS_BUF]` — one of `list_dir`,
  `read_file`, `write_file`, `run_build`, `capture_screen`,
  `shell_exec`.

`entry.command` keeps its existing meaning and now carries the
**gate subject** for four-field lines (the string grants match
against). That is deliberate: `perms_command_grantable`,
`perms_allow_once_begin/finish`, `perms_allow_forever`, and
`perms_deny` all operate on `entry.command`, so allow-forever and
deny needed no changes at all to work over subjects, and
allow-forever's editable pattern still defaults to
`entry.command` (the full subject), exactly as `perm_arm_forever`
already prefills it. `PERMS_KEY_BUF` grew to fit the four-field
line; it is a size macro only.

Parsing (`perms_parse_line`, both forms accepted):

- Legacy `"<ts>\tPENDING\t<command>"` → `origin = "stdio"`,
  `tool_class = "shell_exec"`, `command` = the command.
- New `"<ts>\tPENDING\t<origin>\t<subject>"` → `origin` as
  recorded, `command` = the subject, class derived from the
  subject's first token when it is one of the six known tools,
  else `shell_exec`. The fall-through is the tailnet shell_exec
  case: a shell subject is the bare command and has no prefix.
  (The split is unambiguous because the server collapses tabs to
  spaces when recording, so a legacy command never contains a
  tab.) Empty origin or empty subject is rejected.

## 2. Card rendering: nothing new to draw, two fields available

The existing renderer already shows everything Phase 2 requires,
because `perms_format_prompt` (called by both `perm_card_height`
and the card paint loop) now emits, in order:

```
Permission requested at <timestamp>
Tool: <tool_class>
Class: <tool_class>
Connection (origin): <origin>
[This call arrived over the tailnet.]            <- tailnet only
[A screenshot was requested, by the '<origin>' connection.]
                                                 <- capture_screen only
[This write_file request would write the file at path: <path>
 Byte count recorded in the subject: <n> bytes.] <- write_file only,
                                                    when the subject
                                                    has the recorded
                                                    shape
Command / subject (the recorded argument summary), as recorded:
<subject>
<the recorded-form caveat paragraph, unchanged from Area E>
<the probably-truncated paragraph, unchanged, at the 511 cap>
```

So: **no card-rendering change is required.** If you want an
origin/class tag in the card header (the `"Permission"` label in
the paint loop), the fields are on the card's own copy:
`g_perm_cards[i].entry.origin` and `.entry.tool_class`. Do not
re-parse `entry.command` in main.c for this; the parser already
derived both.

## 3. Allow once: the one branch main.c must add

`perm_allow_once` in main.c currently always calls
`perms_allow_once_begin` (the re-issue path). Split it on the
entry, before calling either:

```c
static void perm_allow_once(int idx) {
    MtPermEntry entry = g_perm_cards[idx].entry; /* copy, as today */
    char why[256];
    if (!perms_command_grantable(entry.command, why, sizeof why)) {
        add_message(KIND_TETHER, "Tether", why);
        refresh();
        return;
    }
    if (strcmp(entry.origin, "stdio") == 0 &&
        strcmp(entry.tool_class, "shell_exec") == 0) {
        /* Existing path, unchanged: the g_busy /
         * perms_allow_once_in_flight() guard, g_once_entry,
         * g_busy = 1, perms_allow_once_begin(&entry,
         * perms_reissue, NULL), and the WM_TETHER_RESULT /
         * WM_TETHER_GONE / Disconnect finish hooks all stay
         * exactly as they are. Legacy entries parse to exactly
         * this origin/class pair, so old behavior is preserved
         * bit for bit. */
        ...
        return;
    }
    /* Everything else: new tool classes, and any tailnet-origin
     * call. The app did not originate these and cannot re-issue
     * them (for write_file it never sees the content; a tailnet
     * caller is remote), so grant without re-issuing. This path
     * starts no call: do NOT apply the g_busy guard, do NOT set
     * g_busy, do NOT touch g_once_entry. */
    if (perms_allow_once_grant(&entry)) {
        perm_resolve(idx,
            "granted once; the caller may retry now (nothing was "
            "re-issued from here; the temporary grant is removed "
            "by the usual sweep)");
    } else {
        add_message(KIND_TETHER, "Tether",
            "Allow once could not be done; the reason is in "
            "app.journal in the data folder.");
    }
    refresh();
}
```

Facts the wiring relies on:

- `perms_allow_once_grant(const MtPermEntry *entry)` is new in
  `perms.h`. It checks grantability on the subject exactly as on
  a command (fail closed, reason journaled), writes the transient
  companion record first and then the exact-subject line in
  grants.txt (the same mechanics as begin), marks the entry
  resolved, and journals: "allow-once (grant only, no re-issue):
  ... granted once, the caller may retry now". Returns 1 when the
  grant was written.
- It never enters the begin/finish in-flight state
  (`perms_allow_once_in_flight()` stays 0), so the existing finish
  hooks neither need nor want a call for it.
- The transient grant line **stays** in grants.txt after a grant;
  that is what lets the caller's retry pass the gate. It is
  removed by the existing sweep paths only (the startup sweep in
  `perms_init` at the latest). Do not call
  `perms_allow_once_finish` for a granted entry: finish is keyed
  to the stdio in-flight entry and would remove the grant before
  the retry.
- The outcome wording above is the honest card text; keep its
  substance (granted once / caller may retry now / nothing
  re-issued). The journal carries the same wording.

Allow forever and Deny need **no** wiring change: both already
pass `entry.command`, which is now the subject, and
`perm_arm_forever`'s prefill is already the full subject (the
owner may trim it to a trailing-`*` prefix in the edit box, as
before).

## 4. Listener line in the STATUS block

New pure helper in `perms.h`:

```c
int perms_parse_listener_line(const char *machine_status_text,
                              char *out, size_t out_len);
```

Returns 1 and the trimmed value of the first line that starts
with `listener:` (e.g. `off`, `listening 100.64.0.1:8737`,
`connected 100.64.0.2`); returns 0 with `out` emptied when no such
line (or only an empty value) is present, or when the value would
not fit `out` whole. Pure: no globals, no files; main.c renders
only what it returns and shows nothing when it returns 0 (an
older server sends no listener line; never guess).

Wiring, exactly:

1. Add one static next to `g_status`:
   ```c
   static char g_listener_status[128] = "";
   ```
2. Populate it in `WM_TETHER_RESULT`, inside the existing
   generation/state guard, alongside the `shell_exec` poll (the
   machine_status result text is `res->text` at that point; this
   is the only place machine_status text is available to parse):
   ```c
   if (strcmp(res->tool, "machine_status") == 0) {
       if (!perms_parse_listener_line(res->text,
                                      g_listener_status,
                                      sizeof g_listener_status))
           g_listener_status[0] = '\0';
   }
   ```
3. Clear it where the status is reset: in the
   `WM_TETHER_CONNECTED` ok branch (next to `set_status(st)`) and
   in `WM_TETHER_GONE` / the Disconnect branch of
   `on_connect_click` (next to `set_status("not connected")`), so
   a stale line never outlives its server. Per the spec the line
   is "refreshed on Connect and when machine_status runs": on
   Connect it starts empty, and it fills from the first
   machine_status result after that. If you want it populated
   immediately at Connect rather than on the owner's first
   machine_status click, call `run_tool("machine_status")` once
   at the end of the Connected ok branch; that goes through the
   normal `g_busy` discipline and its result lands in the same
   hook in step 2. (Not done in perms; the choice is main.c's.)
4. Render it in `paint()`'s STATUS block, right after the
   `g_status` draw and its `ry` advance, only when non-empty:
   ```c
   if (g_listener_status[0]) {
       char lbuf[160];
       snprintf(lbuf, sizeof lbuf, "listener: %s", g_listener_status);
       float lh = mt_measure_text(g_draw, lbuf, RAIL_W - PAD * 2,
                                  12.0f, 0);
       if (lh < 16.0f) lh = 16.0f;
       mt_draw_text(g_draw, lbuf, PAD, ry, RAIL_W - PAD * 2,
                    lh + 4.0f, 12.0f, COL_TEXT, 0);
       ry += lh + 12.0f;
   }
   ```
   (Same measure/draw/advance shape as the `g_status` lines
   directly above it, so the Connect button below shifts down
   correctly.)

## 5. What is NOT wired by this area

A live tailnet request surfacing as a card, a real caller's retry
passing on a `perms_allow_once_grant` grant, and the listener
line showing a real `listening <tailnet addr>:<port>` all await
JD's workstation, with the rest of Phase 2 section 9. Bench proof
here is the native perms suite (139/0) and the whole
`tests/build-check.sh` staying green, including the app
cross-compile against the extended header.
