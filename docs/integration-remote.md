# Phase 3 integration note: the remote transport (App crew)

Branch: `phase3/app`. Files (this crew's pen):
`app/remote.c`, `app/remote.h`, `tests/test_remote.c`,
`tests/bridge_double.c`, this note, and — by coordinator
ruling — the Phase 3 key additions in `app/config.c` (the
file-creation header comment only; no behavior change) and
`app/config.h` (the key-list comment only). Nothing else was
edited: `app/main.c`, `app/settings.c/h`, `app/agent.c/h`,
`app/tether.c/h`, and `server/*` are untouched. The coordinator
integrates this branch last and implements everything below in
`main.c` and `settings.c/h` personally.

Implements docs/CHAT-SPAN.md section 4 (the module, the 4.1
mapping table, the 4.2 config keys, the 4.3 threading and
supervision discipline, the 4.4 statuses) and section 7.1
(verification). Section 4.5 is specified below as hooks, not
implemented (settings is the coordinator's pen).

## What remote.c is

Two halves in one file, the factoring the task required:

- **The protocol core** (platform-neutral C, libc +
  `server/json.c`): frame parsing, the `chat/done` to
  `MtAgentDone` mapping, chunk line splitting with partial-line
  and split-UTF-8 holding, the status machine, the send gate,
  generation discipline, chatd-death accounting. Declared
  unconditionally in `remote.h` as `RemoteCore`, `RemoteSink`,
  and the `remote_core_*` / `remote_done_from_frame` /
  `remote_splitter_*` / `remote_images_enum` /
  `remote_status_text` functions. A native harness drives this
  core with no Win32 present (the transport-free seam pattern
  of `server/chatd.c`).
- **The Win32 transport** (under `#ifdef _WIN32` in the same
  file): spawns and supervises `tether-chatd` over anonymous
  pipes with `tether.c`'s discipline — one worker (reader)
  thread owns chatd's stdout and the frame parser, a waiter
  thread owns the process exit, writes to chatd's stdin are
  serialized by a critical section, the core's generation
  counter is bumped on every transport start/stop, and core
  payloads are posted to the notify window as `WM_AGENT_LINE` /
  `WM_AGENT_ACTIVITY` / `WM_AGENT_DONE` / `WM_AGENT_GONE` with
  agent.h's exact payload ownership (heap, freed once by the
  window). chatd's stderr goes to NUL, as the server's does in
  `tether.c`.

Behavior, per the design:

- On spawn, remote.c sends `chat/config` (port from
  `remote_port`, `remote_host` when set; **never** a
  `chat_token` — see "Token discipline") then `chat/hello` on
  Leg A.
- `chat/chunk` text is split into lines for `WM_AGENT_LINE`
  (trailing partial line held until its newline or the turn's
  end; a chunk boundary inside a multi-byte UTF-8 sequence
  holds the sequence's bytes). `chat/activity` posts verbatim.
  `chat/tool_call` posts `tool: <summary>`;
  `chat/tool_result` posts `tool result: <summary>` (or
  `tool error: <summary>`), with the full result text following
  as further activity lines when it is <= 2 KiB. A tool_result
  carrying an image posts one further activity line,
  `tool result image: <name>` (the image bytes themselves are
  not saved beside the session — see "Known incompletes").
- `chat/done` becomes `MtAgentDone` per section 4.1 for all
  five wire states (`ok`, `error`, `stopped`, `driver_gone`,
  `tools_down`). A `driver:"empty"` turn_ack makes the turn's
  done carry `spawn_failed = 1`. `images_delivered` maps
  `none`/`args`/`stdin` to the matching enum and `blocks` to
  `AGENT_IMAGES_ARGS`; the exact wire word is kept in
  `RemoteStatusInfo.last_images_word` for the session record
  (the main.c hook below), and a `truncated:true` flag is kept
  in `last_done_truncated`.
- Leg B dropping mid-turn (a `chat/status` with
  `bridge:"gone"` while a turn runs) closes the turn in the
  core with a `WM_AGENT_DONE` whose text is the partial reply
  and whose `error` is the app's own note, exactly section
  3.7's sentence: "connection to the bench endpoint lost
  during this turn; the partial reply above is all that
  arrived". No `chat/done` is synthesized from chatd frames.
- chatd exiting mid-turn completes the turn with
  `spawn_failed = 1` and error "the chat rendezvous exited
  during this turn" (section 4.3); between turns it posts
  `WM_AGENT_GONE` with wParam = chatd's exit code and lParam =
  the transport generation. A **second** chatd death in one app
  run sets the RENDEZVOUS_DOWN status and refuses sends
  (`remote_core_check_send` returns `REMOTE_UNREACHABLE`) until
  the user reconnects via `remote_connect` after a
  `remote_shutdown` — there is no silent restart loop. (A plain
  not-found spawn failure does not consume the death budget: it
  completes the send through `WM_AGENT_DONE` with
  `spawn_failed = 1`, mirroring agent.c, and stays retryable.)
- Connect grace: `remote_start` with no bridge connected waits
  out the remainder of the 10 s grace from transport start
  (polling the core status), then the core's send gate refuses:
  `REMOTE_UNREACHABLE (-4)` for waiting / target mismatch /
  rendezvous down, `REMOTE_AUTH_REFUSED (-5)` after an auth
  refusal, `AGENT_NOT_CONFIGURED (-2)`, `AGENT_BUSY (-1)`.
  DRIVER_EMPTY and TOOLS_DOWN do **not** refuse sends (states
  6 and 7: the empty seat completes through ack + done; tools
  down continues tool-less).
- Images: `remote_start` reads each image file, base64-encodes
  it inline per section 3.6, and enforces the caps (4 MiB per
  image, 8 MiB per turn, decoded). A turn over the caps is not
  sent: `remote_start` returns `AGENT_BAD_ARGS` and main.c
  renders the refusal (hook 4 below). MIME is chosen by file
  extension (png/jpg/jpeg/gif/bmp).
- The session id on the wire is read from `active_session`
  through `app/config.h` at send time (hook 1 explains why).
  Turn ids are minted in `remote_start` as UTC
  `yyyymmdd-hhmmss-NNNN` with a per-process counter.

## Token discipline

`chat-token.txt` lives in the data directory resolved by
`server/core.h`'s `tether_data_dir` (the same resolution chatd
uses). remote.c checks **presence only**: the file exists and
holds at least one non-whitespace byte. The value is never
stored, copied, compared, logged, or placed in a frame by
remote.c; `chat/config` frames built by
`remote_core_build_config_frame` have no token field at all.
Rotation therefore does **not** travel through remote.c: the
Settings hook below writes the file and restarts the transport
so the new chatd reads it.

## Config keys (landed on this branch)

`app/config.h`'s key list and `app/config.c`'s file-creation
header now name the section 4.2 keys: `agent_transport`,
`remote_target`, `remote_host`, `remote_port`,
`remote_chatd_command`. No other config behavior changed; all
reads go through `mt_config_get` / `mt_config_get_long` as
every other module does. Defaults remote.c applies:
`remote_target` = `bench`, `remote_port` = `8738`,
`remote_chatd_command` empty = `tether-chatd.exe` beside the
app exe, `remote_host` empty = not sent in `chat/config`.

## main.c hooks (coordinator implements, exactly)

Include `"remote.h"` beside `"agent.h"`. Add one file-scope
helper and use it at every call site below:

```c
static int chat_is_remote(void) {
    char transport[16];
    return mt_config_get("agent_transport", transport,
                         sizeof transport) &&
           strcmp(transport, "remote") == 0;
}
```

Local mode is behaviorally unchanged: when `chat_is_remote()`
is 0, every site below calls the agent function exactly as
today and no remote function is called.

1. **Send site** (`edit_send`, currently the `agent_start`
   call at about line 546). Replace with a selection:

   ```c
   int rc = chat_is_remote()
       ? remote_start(g_hwnd, utf8,
                      stored_count ? paths : NULL, stored_count)
       : agent_start(g_hwnd, utf8,
                     stored_count ? paths : NULL,
                     stored_count);
   ```

   remote_start reads the session id itself from
   `active_session` through config (agent_start's signature
   carries no session id; `g_session_id` in main.c is the same
   value `mt_config_set("active_session", ...)` maintains, so
   the wire id is the store's id, per section 3.8). No main.c
   change is needed for session identity beyond keeping
   `active_session` current, which it already does.

2. **Not-configured / refusal cards at the same site.** Extend
   the existing `rc == AGENT_NOT_CONFIGURED` branch: when
   `chat_is_remote()`, the card text comes from
   `remote_not_configured_text(txt, sizeof txt)` instead of
   `agent_not_configured_text`, and the same text is appended
   to the session as the `tether` turn, exactly as the local
   branch does. Add a sibling branch for the remote-only
   codes, with the same rendering (card + session append):

   ```c
   } else if (rc == REMOTE_UNREACHABLE ||
              rc == REMOTE_AUTH_REFUSED) {
       char txt[512];
       remote_not_configured_text(txt, sizeof txt);
       add_message(KIND_TETHER, "Tether", txt);
       mt_session_append(g_session_id, "tether", "Tether",
                         txt, "");
   }
   ```

   `remote_not_configured_text` renders the current section
   4.4 state (not-configured, rendezvous down, unreachable,
   auth refused, target mismatch), so this one branch covers
   every refusal state.

3. **Busy / running state.** The existing `rc == AGENT_BUSY`
   branch and the `rc == AGENT_OK` branch (sets
   `g_agent_running = 1`, creates the in-progress card) work
   unchanged for remote turns: the messages are the same
   `WM_AGENT_*` set.

4. **Image-cap refusal.** When `chat_is_remote()` and
   `rc == AGENT_BAD_ARGS` and the message was non-empty (the
   local meaning of BAD_ARGS), the turn was refused because
   its images exceed section 3.6's caps. Render this card and
   session-append it, in section 7's plain style:

   "Those images are too large to send to the remote endpoint
   (4 MB per image, 8 MB per message), so the message was not
   sent. The images are still stored beside the session."

   (The stored-beside-the-session half is already true: the
   existing send path stores attachments before the transport
   is called.)

5. **Image carriage note.** The existing block after the send
   that computes `mt_image_carriage_mode(args, configured)`
   from `agent_command`/`agent_args` is local-only: skip it
   when `chat_is_remote()` (the wire carriage is inline, and
   the completion's `images_delivered` governs the record —
   see hook 8). The "images could not be stored" branch above
   it stays as it is for both transports.

6. **Stop sites.** There are four `agent_stop()` call sites:
   the Esc branch in `edit_proc` (about line 691), the two
   view/panel stop paths (about lines 1169 and 2155), and the
   Stop-button click (about line 2154's neighbor at 2154 —
   the `g_stop_rect` handler). At each, dispatch on the
   transport that owns the running turn. The running turn's
   transport is the one `g_agent_running` was set by, so keep
   a file-scope `static int g_turn_remote;` set in the send
   site (`g_turn_remote = chat_is_remote();` when
   `rc == AGENT_OK`) and dispatch:

   ```c
   if (g_turn_remote) remote_stop(); else agent_stop();
   ```

   `remote_stop` sends `chat/stop`; the bridge's
   `chat/done` (state stopped, partial text) completes the
   card through the existing WM_AGENT_DONE path, including
   the "[stopped]" suffix and the "Turn stopped by the user."
   session append.

7. **Connect / shutdown lifecycle.** In `WM_CREATE` (or
   wherever the active session is resolved at startup, about
   line 1938), after the session is loaded: if
   `chat_is_remote()`, call `remote_connect(g_hwnd)` and
   render the current status as a Tether card via
   `remote_get_status_info` + `remote_status_text` (hook 9).
   In `WM_DESTROY` (about line 2622), call `remote_shutdown()`
   beside `agent_shutdown()` — it is safe when never started.
   When Settings saves a transport change (the settings hook
   below reports it through the existing save flow), main.c
   calls `remote_connect(g_hwnd)` on a switch to remote, and
   `remote_shutdown()` on a switch to local.

8. **WM_AGENT_DONE completion additions** (the existing
   handler at about line 2408). Three additions, all inside
   the non-`spawn_failed` path unless noted:
   - **Error-bearing completions.** When `done->error[0]` is
     non-empty and `done->spawn_failed` is 0 (the Leg B drop
     note and `driver_gone`), the current handler would only
     append the exit-code suffix. Add, after finalizing the
     card: a Tether card carrying `done->error` verbatim and
     a matching session append
     (`mt_session_append(g_session_id, "tether", "Tether",
     done->error, "")`). This is what makes the section 3.7
     note a labeled app note in the record, not just on
     screen.
   - **The session tool turn for the images word (section
     4.1's carriage case).** After the assistant append, when
     `chat_is_remote()` (use `g_turn_remote`), append exactly
     one tool turn naming the wire word:
     ```c
     RemoteStatusInfo ri;
     remote_get_status_info(&ri);
     char note[64];
     snprintf(note, sizeof note, "images_delivered: %s",
              ri.last_images_word);
     mt_session_append(g_session_id, "tool", "Tether", note,
                       "");
     ```
     `last_images_word` is the exact wire word (`none`,
     `args`, `stdin`, or `blocks`) from the turn's
     `chat/done`; `MtAgentDone.images_delivered` maps
     `blocks` to `AGENT_IMAGES_ARGS`, so this tool turn is
     where the exact word is preserved, as the design
     specifies. (Also append the same note when
     `ri.last_done_truncated` is 1, as a second tool turn
     reading `reply truncated on the wire` — the bridge's
     journal holds the whole; the app's record should say
     its copy was cut.)
   - Nothing else in the handler changes: payload freeing
     (`free(done->text); free(done);`) already matches the
     ownership remote.c posts with.

9. **Status card rendering.** remote.c posts no dedicated
   status message (the design gives the window the
   `WM_AGENT_*` contract only), so status cards render at
   these points, each time by
   `remote_get_status_info(&info)` +
   `remote_status_text(info.status, &info, ...)` into a
   Tether card: (a) after `remote_connect` at startup and on
   transport switch; (b) in the `WM_AGENT_GONE` handler when
   remote (replacing the local "session agent process
   exited" text with the status text — but first drop the
   GONE when `lp != 0 && (unsigned)lp != remote_generation()`,
   since remote GONEs carry their generation in lParam and
   agent.c's carry 0); (c) on the refusal branches of hooks
   2 and 4 (already specified there). The Settings live
   status line (below) covers continuous display.

10. **Session-swap guards.** The existing `g_agent_running`
    guards (new/load session, about lines 760 and 779) need
    no change: `g_agent_running` is set for remote turns too,
    and a transport switch mid-turn is refused by Settings
    (below), so a live turn's transport cannot change under
    it.

## settings.c/h hooks (coordinator implements, section 4.5)

Model (`settings.h` / `settings.c`), following the existing
typed-accessor pattern over `app/config.h`:

- `MtSettings` gains: `char agent_transport[16]` (`local` /
  `remote`, default `local`), `char remote_target[128]`
  (default `bench`), `char remote_host[64]`, `char
  remote_port[8]` (text, as the other numeric-ish fields are
  handled by the view; validate 1..65535 on save, default
  `8738`), `char remote_chatd_command[MT_SETTINGS_PATH_MAX]`.
- Accessors in the existing style:
  `mt_settings_get/set_agent_transport`,
  `mt_settings_get/set_remote_target`,
  `mt_settings_get/set_remote_host`,
  `mt_settings_get/set_remote_port`,
  `mt_settings_get/set_remote_chatd_command`, plus
  `mt_settings_transport_valid(const char*)` mirroring
  `mt_settings_agent_mode_valid`. `mt_settings_load` fills
  the new fields with the defaults above when keys are
  absent; `mt_settings_save` writes them through
  `mt_config_set` and refuses an invalid transport or port
  (nothing written, mirroring the agent_mode rule).
- **Transport switch guard:** the Settings save path must
  refuse a transport change while a turn is in flight.
  settings.c cannot see main.c's `g_agent_running`, so the
  window passes the fact in: add
  `int mt_settings_save_ex(const MtSettings*, int turn_running)`
  or a view field `int turn_running` on `MtSettingsView` that
  main.c sets before paint/save; when it is 1 and
  `agent_transport` differs from the stored value, the save
  reports "Stop the running turn before switching transports"
  in the view's status line and writes nothing. (The
  coordinator picks the exact plumbing; the behavior is the
  requirement, per section 4.2's last paragraph.)

View (the Remote section, shown when the transport selector
is touched / remote is selected):

- New `MtSettingsField` entries after `MT_FIELD_VOICE_WAKE`:
  `MT_FIELD_TRANSPORT`, `MT_FIELD_REMOTE_TARGET`,
  `MT_FIELD_REMOTE_HOST`, `MT_FIELD_REMOTE_PORT`,
  `MT_FIELD_REMOTE_CHATD_COMMAND`,
  `MT_FIELD_REMOTE_TOKEN_REPLACE`, with hit regions in the
  existing style. The transport field is a two-state toggle
  (Local agent / Remote endpoint) rather than free text if
  the view's discipline allows; either way it writes
  `agent_transport` through the model.
- Labels: the host field is labeled "This machine's tailnet
  address" with the hint text "use the address Tailscale
  reports" (no auto-fill; the app does not shell out to
  Tailscale, per section 4.5).
- **Chat pairing token surface.** A masked row that shows
  only "set" or "not set". Presence is computed the same way
  remote.c computes it (file `<data dir>/chat-token.txt`
  exists with a non-whitespace byte; the data dir resolves
  through `tether_data_dir` from `server/core.h`, which
  settings.c does not currently link — the coordinator adds
  the include; the value is never read into a settings
  buffer except in the two write paths below).
  - **Generate button** (new click kind, e.g.
    `MT_SETTINGS_CLICK_TOKEN_GENERATED`): mint 128 bits from
    the OS CSPRNG (`BCryptGenRandom` on Windows, the module's
    platform seam — settings.c already has one for Tailscale
    and the browser), hex-encode (32 chars), write it as the
    single line of `chat-token.txt` (0600 where the OS offers
    it), and show the value **once** in a copyable read-only
    box in the view (a new view buffer, e.g.
    `char token_once[64]` plus a `show_token_once` flag,
    cleared on any view switch or save) with the instruction
    text: "This is the chat pairing token. It will not be
    shown again. Carry it to the bench by a channel you
    choose and put it in the bridge config as chat_token."
    The value is never written to `tether-app.conf`,
    `app.journal`, or any log.
  - **Replace field + button** (click kind
    `MT_SETTINGS_CLICK_TOKEN_REPLACED`): the pasted value is
    written to `chat-token.txt` the same way and the field is
    cleared immediately; no show-once box (JD already has
    this value).
  - **After either write**, if the remote transport is
    active, the window restarts it so the running chatd
    learns the new token from the file: main.c calls
    `remote_shutdown()` then `remote_connect(g_hwnd)`. This
    deliberately does not use `chat/config`'s `chat_token`
    field: the token value never enters remote.c (see "Token
    discipline"). chatd's persist-from-config path remains
    available for a future sender; v1's rotation path is
    file + restart.
- **Live status line.** One read-only row in the Remote
  section, refreshed on every paint from
  `remote_get_status_info` + `remote_status_text`, including
  the tools-leg sub-state (it is part of the TOOLS_DOWN
  text). settings.c will need `remote.h` — note remote.h's
  Win32 half declares the status functions, and its core half
  is platform-neutral, so the native settings test can link
  `app/remote.c`'s core or stub the two functions; the
  coordinator decides (the bench build of test_settings
  currently links settings.c + config.c + core.c only).

First-run checklist additions (only when remote is
selected):

- Three new checks, appended to `MtCheckId` (e.g.
  `MT_CHECK_REMOTE_TOKEN`, `MT_CHECK_REMOTE_CHATD`,
  `MT_CHECK_REMOTE_HOST`) with probe fields on
  `MtFirstRunProbes`: `int chat_token_set` (presence, as
  above), `int chatd_exe_present` (`tether-chatd.exe` beside
  the app, or at `remote_chatd_command` when set), and
  `const char *remote_host` for the format check.
- Semantics per section 4.5: all three are **reported, never
  blocking for local mode** — they are only added to the
  results when `agent_transport` is `remote` (the probe
  filler needs the transport value; add `const char
  *agent_transport` to the probes or gate in
  `mt_first_run_run`'s caller). The host check is a format
  check only: the value parses as an IPv4 address inside
  100.64.0.0/10; its name/detail must say it is a format
  check, not a reachability claim. Remedies name Settings'
  Remote section (token), the build (chatd), and Tailscale's
  reported address (host), in the established voice.

## Build wiring (coordinator)

- `build.bat` / `CMakeLists.txt`: add `app/remote.c` to the
  app file list (it needs no new libraries beyond what
  agent.c/tether.c already use).
- `tests/build-check.sh`: add `app/remote.c` to the app
  cross-compile line, and add the remote suites beside the
  chatd block:

  ```
  gcc -std=c17 -Wall -Wextra -O2 -o build/test_remote \
      tests/test_remote.c app/remote.c server/json.c
  gcc -std=c17 -Wall -Wextra -O2 -o build/bridge_double \
      tests/bridge_double.c server/json.c
  ./build/test_remote
  for s in notconfigured unreachable auth empty normal stop; do
      ./build/test_remote loopback $s
  done
  ```

  The loopback mode needs `build/tether-chatd` (already built
  earlier in build-check.sh) and honors `CHATD_BIN` /
  `BRIDGE_DOUBLE_BIN` overrides. It binds 127.0.0.1:18739 via
  chatd's `MUSE_TETHER_CHATD_ADDR` hook and uses a throwaway
  token in a temp `MUSE_TETHER_HOME`.
- The exact MinGW command this crew demonstrated warning-clean
  (win32-thread flavor from the bench toolroot):

  ```
  x86_64-w64-mingw32-gcc-win32 -std=c17 -Wall -Wextra -O2 \
      -mwindows -municode -o build/muse-tether-app.exe \
      app/main.c app/tether.c app/update.c app/config.c \
      app/agent.c app/remote.c app/session.c app/image.c \
      app/panels.c app/perms.c app/voice.c app/voice_match.c \
      app/settings.c app/draw_d2d.c server/json.c server/core.c \
      -ld2d1 -ldwrite -ldwmapi -lole32 -luser32 -lgdi32 \
      -lwindowscodecs -lcomdlg32 -lshell32
  ```

  MSVC note: remote.c uses `_stricmp` and `_snwprintf` in the
  same style as agent.c/tether.c, and `server/json.c` as
  tether.c does; nothing new for the workstation build to
  learn.

## Verification on this branch (bench, section 7.1)

- `tests/test_remote.c` unit mode: 39 checks, all passing —
  done mapping for all five states plus the empty-ack
  spawn_failed case, the images mapping (including `blocks`
  and a bogus word), truncated text, status transitions
  through every section 4.4 state driven by scripted
  `chat/status` frames (plus a direct `chat/hello` for the
  READY text's driver fields), chunk splitting across a
  split snowman (E2 98 83 split after its first byte) and a
  split line, generation drop of a stale done, the Leg B
  drop closing note, and the two-death RENDEZVOUS_DOWN rule.
- Loopback mode against the real native chatd + bridge_double:
  all six scenarios passing, repeated batches stable —
  `normal` (order: tool activity, reply lines, done; payload
  ownership counted: every heap payload freed exactly once),
  `stop` (done stopped, partial text "partial " kept),
  `empty` (DRIVER_EMPTY status, gate allows the send, done is
  the empty-seat error with spawn_failed), `auth`
  (AUTH_REFUSED status and gate code; the double exits 2),
  `unreachable` (gate returns REMOTE_UNREACHABLE past the
  grace), `notconfigured` (gate returns AGENT_NOT_CONFIGURED
  with the state-1 text).
- MinGW cross-compile of the full app **with** remote.c:
  warning-clean under `-std=c17 -Wall -Wextra` (command
  above).
- `tests/build-check.sh` on this branch: all passed (it does
  not yet include remote.c; no regressions).

## Deviations and known incompletes (named plainly)

1. **The `blocks` mapping contradicts itself in the design.**
   Section 4.1's table says `blocks` maps to
   AGENT_IMAGES_STDIN's slot; the paragraph below the table
   says it maps to AGENT_IMAGES_ARGS with the exact word
   preserved in the session tool turn. This crew followed
   the paragraph (ARGS + the `last_images_word` carriage of
   hook 8), because it is the more specific and more recent
   statement. The coordinator may rule otherwise at
   integration; the change is one line in
   `remote_images_enum`.
2. **The READY status text cannot name the driver mode/class
   or the tool count in the real span.** Section 4.4 state 8
   wants "driver <mode>/<class>, tools up (9)", but the
   `chat/status` frame (section 3.4, as chatd implements it)
   carries only `endpoint_id`, `driver_configured`, and
   `tools_leg` — chatd consumes the bridge's `chat/hello`,
   which is where mode/class/count live, and does not relay
   it. remote.c's core accepts a direct `chat/hello` (the
   harness's doubles can drive the full READY text), and in
   the real span the READY text falls back to "Remote
   session ready: endpoint '<id>', tools up." Unimplementable
   as written without a chatd change (not this crew's pen):
   either chatd's status frame gains the fields, or the
   design's state-8 text is amended.
3. **agent_start's signature has no session_id.** The wire
   needs one (section 3.5); remote_start reads
   `active_session` through config instead. Sound while
   main.c keeps that key current (it does), but it is an
   implicit coupling the design did not name.
4. **State 1's "remote_target empty" trigger is not
   representable through the config pen.** `mt_config_set`
   removes a key whose value is empty, and `remote_target`'s
   documented default is `bench`, so an absent key still
   names a target. In practice NOT_CONFIGURED rests on the
   chat token's presence. If the coordinator wants an
   explicit-empty state, the Settings surface must write a
   sentinel or the default must go; neither is this crew's
   pen.
5. **Tool-result images are announced, not saved.** A
   `chat/tool_result` image (section 3.6, e.g. a
   capture_screen round trip) reaches the window only as the
   activity line `tool result image: <name>`; the core
   parses the frame and discards the base64 data, so no
   module downstream can save the image beside the session
   from what remote.c posts. Completing section 3.6's app
   half needs either a new window payload for image data or
   remote.c writing the file itself (it knows neither the
   session directory nor the next `.img<N>` index — both are
   main.c/session.c facts). Named incomplete, not papered
   over.
6. **No status-change window message exists.** Status
   changes inside chatd frames update the core silently; the
   window learns at the points hook 9 lists and at Settings
   paints. A `WM_REMOTE_STATUS` message would be an addition
   to the section 4.1 contract ("no additions"), so this
   crew did not invent one.
7. **What bench verification does not prove** (section 7.1
   step 4, restated): a real tailnet path, a real bridge,
   and Windows runtime behavior of remote.c's Win32 half —
   the cross-compile proves it builds warning-clean; the
   protocol behavior is proved against the core through the
   native harness, whose sink contract is the window
   contract, but no Windows process ran on this bench.
