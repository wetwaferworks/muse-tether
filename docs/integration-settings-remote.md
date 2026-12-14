# Phase 3 integration note: the Settings Remote section (Settings wiring crew)

Branch: `phase3/settings-remote`, based on `main` at 172d812.
Files (this crew's pen): `app/settings.c`, `app/settings.h`,
`tests/test_settings.c`, this note. Nothing else was edited:
`app/main.c`, `app/remote.c/h`, `app/config.c/h`, and `server/*`
are untouched.

Implements the "settings.c/h hooks" section of
docs/integration-remote.md (the App crew's specification of
docs/CHAT-SPAN.md section 4.5): the Remote model fields and
typed accessors, the transport switch guard, the Remote view
section, the chat pairing token surface, the live status line,
and the three first-run Remote checks.

## Model (landed in settings.h / settings.c)

- `MtSettings` gains `agent_transport[16]` (default `local`),
  `remote_target[128]` (default `bench`), `remote_host[64]`
  (default empty), `remote_port[8]` (default `8738`), and
  `remote_chatd_command[MT_SETTINGS_PATH_MAX]` (default empty).
  `mt_settings_load` fills the defaults when keys are absent.
- Typed accessors in the existing style:
  `mt_settings_get/set_agent_transport`,
  `mt_settings_get/set_remote_target`,
  `mt_settings_get/set_remote_host`,
  `mt_settings_get/set_remote_port`,
  `mt_settings_get/set_remote_chatd_command`, plus
  `mt_settings_transport_valid` (mirrors
  `mt_settings_agent_mode_valid`) and
  `mt_settings_remote_port_valid` (digits only, 1..65535). The
  transport and port setters validate and refuse like
  `mt_settings_set_agent_mode`.
- `mt_settings_save` writes the five new keys through
  `mt_config_set` and refuses an invalid transport or port
  BEFORE any write (nothing is written, mirroring the
  agent_mode rule).

## The exact main.c hooks

### 1. Transport switch guard: the view-field plumbing

Of the note's two options, this crew picked the **view field**:
`MtSettingsView` gains `int turn_running`. The save flow inside
settings.c (`view_save`, reached by the Save button and by
Enter) already owns the status line, so no new save entry point
was needed.

main.c must do exactly this:

- Keep `g_settings_view.turn_running` current: set it from
  `g_agent_running` whenever the running state changes and
  before each Settings paint/save dispatch (setting it on every
  `mt_settings_paint` call for the Settings view is sufficient,
  because clicks and keys are dispatched after a paint in the
  window's existing discipline).
- Nothing else: when `turn_running` is 1 and the view's
  `agent_transport` differs from the stored value (read through
  `mt_settings_get_agent_transport`, defaulting to `local` when
  absent), the save writes nothing, returns
  `MT_SETTINGS_CLICK_SAVE_FAILED`, and the view's status line
  reads exactly "Stop the running turn before switching
  transports". A same-transport save while a turn runs is not
  guarded. Invalid transport/port saves are refused the same
  way, with their own status texts.

### 2. Token-written signal: the two new click kinds

`mt_settings_click` returns two new `MtSettingsClick` values,
and these return values are the exact signal main.c uses to
learn a token was written:

- `MT_SETTINGS_CLICK_TOKEN_GENERATED`: the Generate button
  minted a token (128 bits from the OS CSPRNG through the
  module's platform seam: `BCryptGenRandom` on Windows,
  `/dev/urandom` in the native seam), hex-encoded it (32
  chars), wrote it as the single line of
  `<data dir>/chat-token.txt` (0600 where the OS offers it;
  on Windows the data directory's ACLs are the offer), and put
  the value in the view's show-once buffer
  (`view->token_once`, `view->show_token_once == 1`).
- `MT_SETTINGS_CLICK_TOKEN_REPLACED`: the Replace button wrote
  the pasted value from the `MT_FIELD_REMOTE_TOKEN_REPLACE`
  field the same way and cleared the field buffer immediately.
  No show-once box for Replace.

On receiving either value, when the remote transport is
active, main.c restarts it so the running chatd learns the new
token from the file (the token value never enters remote.c):

```c
remote_shutdown();
remote_connect(g_hwnd);
```

A failed Generate or Replace returns `MT_SETTINGS_CLICK_NONE`
with the reason in the view's status line; main.c must not
restart the transport for it.

Show-once discipline: the token is drawn read-only beside the
instruction text `MT_TOKEN_ONCE_TEXT` ("This is the chat
pairing token. It will not be shown again. Carry it to the
bench by a channel you choose and put it in the bridge config
as chat_token."). It is cleared (buffer zeroed) on every save
inside `view_save`, and main.c must call
`mt_settings_clear_token_once(&g_settings_view)` on any view
switch away from Settings. The token is never written to
tether-app.conf, app.journal, or any log; the masked row in
the Remote section shows only "set" / "not set", computed by
`mt_settings_chat_token_set()` (presence: `chat-token.txt`
under `tether_data_dir` from server/core.h, which settings.c
already included, exists with at least one non-whitespace
byte; the same computation remote.c makes). The model-level
write paths are also public for tests and tooling:
`mt_settings_mint_chat_token`, `mt_settings_replace_chat_token`,
`mt_settings_chat_token_set_in`.

**Link consequence for the coordinator:** the Windows build
now needs bcrypt for `BCryptGenRandom`: add `-lbcrypt` to the
app link line in `build.bat` / `CMakeLists.txt` and to the
app cross-compile line in `tests/build-check.sh`. The MinGW
command demonstrated warning-clean on this branch is the
integration-remote command with the current app file list,
plus `app/remote.c` (already in that command) and `-lbcrypt`:

```
x86_64-w64-mingw32-gcc-win32 -std=c17 -Wall -Wextra -O2 \
    -mwindows -municode -o build/muse-tether-app.exe \
    app/main.c app/tether.c app/update.c app/config.c \
    app/agent.c app/remote.c app/session.c app/image.c \
    app/panels.c app/perms.c app/voice.c app/voice_match.c \
    app/settings.c app/draw_d2d.c app/palette_file.c \
    app/keys.c app/account.c app/tray.c app/browser_panel.c \
    server/json.c server/core.c \
    -ld2d1 -ldwrite -ldwmapi -lole32 -luser32 -lgdi32 \
    -lwindowscodecs -lcomdlg32 -lshell32 -ladvapi32 -lbcrypt
```

### 3. First-run probes main.c owes: none new

`mt_first_run_probe` (settings.c) fills the three new probe
fields itself from the `MtSettings` it already receives and
from the data directory, so main.c's existing
`run_first_run_checks` works unchanged:

- `probes.agent_transport` points at `settings->agent_transport`
  and `probes.remote_host` at `settings->remote_host` (the
  snapshot is consumed while the caller's settings live, the
  same pattern as repo_dir/agent_command and their buffers).
- `probes.chat_token_set` is `mt_settings_chat_token_set()`.
- `probes.chatd_exe_present` is `remote_chatd_command` when
  that setting is non-empty, else `tether-chatd.exe` beside the
  app (native builds also accept the unsuffixed name).

`mt_first_run_run` appends the three checks
(`MT_CHECK_REMOTE_TOKEN`, `MT_CHECK_REMOTE_CHATD`,
`MT_CHECK_REMOTE_HOST`, appended to `MtCheckId`, so
`MT_CHECK_COUNT` is now 8 and main.c's `g_checks[MT_CHECK_COUNT]`
grows with it) ONLY when the probes' `agent_transport` is
`"remote"`. All three are reported and never blocking
(`blocking == 0`), so they never hold back local mode, where
they are absent entirely. The host check is a FORMAT check
only: the value parses as an IPv4 address inside
100.64.0.0/10; its name is "Remote host format (format check
only)" and its detail says it does not test reachability.
Remedies name the Settings Remote section (token), the build
(chatd beside the app), and Tailscale's reported address
(host), in the established voice.

### 4. Live status line and the linkage claim, verified

The Remote section paints one read-only status row, refreshed
on every paint into `view->remote_status`. On Windows it is
filled by `remote_get_status_info` + `remote_status_text`
(settings.c includes `remote.h`), including the tools-leg
sub-state, which is part of remote.c's TOOLS_DOWN text.

The coordinator's ruling said the native settings test can
link app/remote.c's core because remote.c's Win32 half is
`#ifdef`'d out in a native build. **Verified in part, and
corrected in part:** remote.c's protocol core and
`remote_status_text` are indeed platform-neutral and link
natively (the new test line below proves it). But
`remote_get_status_info` is NOT in the core half: remote.h
declares it only under `#ifdef _WIN32` and remote.c defines
it in the Win32 transport half, so no native code can call
it. settings.c therefore calls the pair through its existing
platform seam: the `_WIN32` branch calls
`remote_get_status_info` + `remote_status_text`; the native
branch fills the line with the plain sentence "Live remote
status appears in the Windows app; no remote transport is
running in this build." That is honest (a native build has
no remote transport) and it keeps every existing native
binary that links settings.c (test_settings' old line,
test_surfaces) linking unchanged.

The exact native settings test line for build-check.sh (the
coordinator mirrors it; the old line also still passes, so
this is additive):

```
gcc -std=c17 -Wall -Wextra -O2 -o build/test_settings \
    tests/test_settings.c app/settings.c app/config.c \
    app/palette_file.c app/keys.c app/remote.c \
    server/core.c server/json.c
```

## View notes

- New `MtSettingsField` entries after `MT_FIELD_VOICE_WAKE`,
  in the note's order: `MT_FIELD_TRANSPORT`,
  `MT_FIELD_REMOTE_TARGET`, `MT_FIELD_REMOTE_HOST`,
  `MT_FIELD_REMOTE_PORT`, `MT_FIELD_REMOTE_CHATD_COMMAND`,
  `MT_FIELD_REMOTE_TOKEN_REPLACE`, with hit regions stored by
  paint in the existing style. `MT_FIELD_PALETTE_FILE` moves
  after them; field indices are symbolic everywhere in the
  tree, so nothing else changes.
- The transport field is a two-state toggle: clicking it
  switches `local` / `remote` (and focuses it). It is also
  typeable, and Save validates through the model either way.
- The host field is labeled "This machine's tailnet address
  (remote_host)" with the hint line "use the address Tailscale
  reports" painted under it. No auto-fill; the app does not
  shell out to Tailscale.
- Generate / Replace buttons store their hit regions in
  `view->tokgen_*` / `view->tokrep_*` on every paint, in the
  existing style.

## Verification on this branch (bench)

- `tests/test_settings.c` extended in its existing style:
  252 checks, 0 failures, under BOTH the old build-check line
  and the new line above. New coverage: model defaults (keys
  absent) and round-trips for the five Remote fields through
  the typed accessors and whole-struct save/load; invalid
  transport/port refused at the setter, at `mt_settings_save`
  (with a sentinel field proving nothing at all was written);
  the switch guard through the view (turn running + changed
  transport = SAVE_FAILED, the exact status text, stored value
  untouched; same-transport save while running passes); token
  presence against the temp data dir (absent / whitespace-only
  / set), mint (32 hex chars, file holds the value,
  tether-app.conf does not), replace (trim, write, junk
  refused, old value kept); the view's Generate/Replace click
  flow (show-once set, cleared by a save; replace field
  cleared immediately); the transport toggle click; the three
  first-run checks present only in remote mode, reported and
  non-blocking; the host format check's accept/reject cases
  (100.64.0.0/10 edges 100.64.0.0 and 100.127.255.255 accept,
  100.63.255.255 and 100.128.0.0 reject, a LAN address, a
  name, and malformed values reject); and the probe filler's
  Remote fields. Two pre-existing test blocks were updated for
  the new model, not weakened: the whole-struct save/load now
  sets the Remote fields (a zeroed struct's empty
  transport/port are invalid by design and must refuse), and
  the local-mode first-run count is 5, not MT_CHECK_COUNT,
  because the Remote checks are remote-only.
- MinGW cross-compile of the full app with remote.c and the
  new settings.c: warning-clean under
  `-std=c17 -Wall -Wextra` (command in hook 2 above).
- `tests/build-check.sh` on this branch: every suite passes
  except one link, and that one is the coordinator's known
  wiring, not a code failure: the app Windows cross-compile
  line does not yet list `app/remote.c` or `-lbcrypt`, so it
  fails with exactly three undefined references from
  settings.c (`remote_get_status_info`, `remote_status_text`,
  `BCryptGenRandom`). The same sources compile and link
  warning-clean with those two additions (hook 2's command,
  demonstrated on this branch). All other build-check lines,
  including the settings native test under its current line
  (252 checks) and the Phase 4 surfaces test that also links
  settings.c, pass unchanged.

## Deviations and known incompletes (named plainly)

1. **remote_get_status_info is Win32-only in remote.h/remote.c**
   (see hook 4). The integration note's sentence "its core
   half is platform-neutral, so the native settings test can
   link app/remote.c's core or stub the two functions" holds
   for remote_status_text but not for remote_get_status_info.
   Resolved here by the platform seam, not by stubbing: a stub
   in the test would have hidden the fact that the native
   build has no live status to show. If the coordinator wants
   the live line in native builds too, remote.c must grow a
   native status source (not this crew's pen).
2. **Token file permissions on Windows.** 0600 is applied on
   POSIX builds via chmod. On Windows nothing extra is set:
   chat-token.txt inherits the data directory's ACLs, which
   is the "where the OS offers it" the note allows, but it is
   named here so it is a decision on record, not an omission.
3. **The show-once box is copyable through the view's buffer,**
   not through a native edit control: settings.c draws
   `view->token_once` read-only, and any text selection the
   window implements over the Settings surface reads that
   buffer. If main.c has no selection mechanism over painted
   text, JD's copy path is the buffer itself; a real edit
   control would be a main.c surface change (not this crew's
   pen).
4. **What bench verification does not prove:** Windows
   runtime behavior of the BCryptGenRandom seam, the live
   status line against a running transport, and the token
   restart flow in the real window. The cross-compile proves
   the Win32 half builds warning-clean; the native test
   proves the model, guard, token file, and checks logic.
