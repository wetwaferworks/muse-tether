# Integration notes: Area B (Voice)

Branch `buildout/b`. Implements docs/BUILD-OUT.md section 6:
dictation and voice commands through Eagle Ear C, runtime-loaded.
Everything below is what the coordinator needs to wire `app/main.c`
and the build files; no other files were touched.

## Files

- `app/voice.c`, `app/voice.h` — the module (public API below).
- `app/voice_match.c`, `app/voice_match.h` — the command matcher as
  its own translation unit. This split is deliberate: the matcher is
  a pure function with no Windows headers, so `tests/test_voice.c`
  compiles it natively on the bench. `voice.h` includes
  `voice_match.h`, so the window sees `voice_match_command` through
  `voice.h` alone.
- `tests/test_voice.c` — native unit test (49 cases).

## Build additions (coordinator's pen: build.bat, CMakeLists.txt,
## tests/build-check.sh)

- Add `app/voice.c` and `app/voice_match.c` to the app sources.
- **No new link libraries.** The Eagle Ear DLL is loaded at runtime
  (`LoadLibraryW` + `GetProcAddress`, both kernel32, already
  linked). That is deliberate: "engine absent" must be a normal
  runtime state, not a link failure.
- Wire the native test into the build check, mirroring the session
  test: compile `tests/test_voice.c` with `app/voice_match.c`
  (include dir `app`), run it, require exit 0.

## Lifecycle hooks in main.c

- After the main window is created: `voice_init(hwnd)`. It never
  fails the app; it returns 1 when the worker thread is running and
  0 when voice is absent (DLL missing or incomplete). Either way
  the current status is posted back as `WM_VOICE_STATUS` (from the
  worker after its probe, or synchronously when absent).
- In the shutdown path, call `voice_shutdown()` **before** the
  window is destroyed: the worker posts to that window. It stops
  the worker, closes the engine, and frees the DLL.

## Window messages (all defined in voice.h)

`WM_APP + 1..+8` were taken; voice takes `+9..+12`.

| Message | Value | Payload | Ownership |
| --- | --- | --- | --- |
| `WM_VOICE_PARTIAL` | `WM_APP + 9` | lParam = `char*`, heap UTF-8 live preview text | Window frees with `free()` |
| `WM_VOICE_FINAL` | `WM_APP + 10` | lParam = `char*`, heap UTF-8 finished phrase | Window frees with `free()` |
| `WM_VOICE_COMMAND` | `WM_APP + 11` | lParam = `VoiceCommand*`, heap struct (`action`, `arg`, `phrase`) | Window frees with `free()` |
| `WM_VOICE_STATUS` | `WM_APP + 12` | wParam = `VoiceStatus`; lParam = 0, or a heap `char*` detail line | Window frees lParam with `free()` when non-NULL |

Notes:

- Empty FINALs are never posted (the engine emits them for dropped
  filler sounds). PARTIALs are only posted when non-empty.
- An engine `ERROR` event (for example out of memory mid-phrase)
  arrives as `WM_VOICE_STATUS` with the **current** status in
  wParam and the engine's message as the heap detail line in
  lParam: card the detail line; the status itself has not changed.
- If a posted message is dropped because the window is going away,
  its payload must still be freed by whoever drops it.
- On `WM_VOICE_STATUS`, the card text is
  `voice_status_text((VoiceStatus)wParam)`, replaced by the detail
  line when lParam is non-NULL. Statuses: `VOICE_ABSENT` (no DLL),
  `VOICE_NO_MODEL`, `VOICE_NO_MIC`, `VOICE_READY`, `VOICE_LISTENING`.

## Mic button and Ctrl+Alt+Space

- A Mic button in the input area toggles push-to-talk:
  `voice_status() == VOICE_LISTENING` → `voice_stop_dictation()`,
  otherwise `voice_start_dictation()`. Label/state follows the
  status: "Mic" when READY, "Listening..." while LISTENING, greyed
  "Voice off" for ABSENT / NO_MODEL / NO_MIC. Clicking it while
  degraded is still safe: the module re-posts its status so the
  window can card the reason (that is the remedy surface).
- Ctrl+Alt+Space **while the window is focused** is the same
  toggle. Handle it in the window's key handling (do not use
  `RegisterHotKey`: that would make it global, which the spec does
  not ask for).

## How dictation text reaches the input box

- The window keeps the input box as *committed text + live
  preview*. On `WM_VOICE_PARTIAL`, replace the preview portion with
  the payload (the payload is the engine's current best text for
  the phrase being spoken, whole, not a delta).
- On `WM_VOICE_FINAL`, the payload replaces the preview and becomes
  committed input text (appended after any existing text, with a
  separating space when the box is non-empty). This is the only
  path by which dictation lands.
- **Dictation never sends.** No message from this module triggers a
  send; the user presses Send (or says "tether send", below).

## How WM_VOICE_COMMAND actions map onto existing window actions

First, per the spec, the window announces the command as a card
before running it, using the struct's `phrase` field (what the user
actually said). Then:

| `action` | `arg` | Window action (existing) |
| --- | --- | --- |
| `connect` | "" | The Connect action: `tether_start(hwnd)` |
| `disconnect` | "" | `tether_disconnect()` |
| `run` | canonical tool name (`shell_exec`, `repo_status`, `machine_status`, `read_journal`) | The same dispatch as clicking that tool in the rail. For `shell_exec`, the command is the current input-box text (the natural flow: dictate the command, then say "tether run shell exec"); if the input box is empty, card plainly that shell exec needs a command in the input box and run nothing |
| `check_for_updates` | "" | The existing Check for updates action (the update flow behind `WM_TETHER_UPDATE_STEP/DONE`) |
| `send` | "" | The Send action: send the current input-box text through the conversation layer, exactly as the Send button / Ctrl+Enter does. No-op with an honest card when the box is empty |
| `stop` | "" | The Stop action: stop the in-flight agent run (Area A) or cancel the armed shell command, as Esc does today |

Any `action` value not in this table is not produced by the
matcher; if one ever arrives, card it and run nothing.

## Config keys (all read through app/config.h)

| Key | Meaning | Default |
| --- | --- | --- |
| `voice_dll` | DLL file name or path passed to `LoadLibraryW` | `eagle_ear.dll` |
| `voice_model` | Optional explicit model directory, handed to `ee_resolve_model_dir` as its arg | unset: the engine's own resolution (env vars, `eagle-ear-model.txt` beside the exe, then `models\parakeet-tdt-0.6b-v2`) |
| `voice_wake` | Wake word that makes a phrase a command candidate | `tether` |

No downloads, ever: if the model is absent the status is
`VOICE_NO_MODEL` and that is the whole story.

## Degradation summary

- No DLL (or a DLL missing any used `ee_*` entry point) →
  `VOICE_ABSENT`, `voice_init` returns 0, no worker thread.
- DLL present, resolved model dir has no
  `model_weights.safetensors` → `VOICE_NO_MODEL`. (The weights file
  is the same probe the engine's own fallback resolution uses.)
- Model present but `ee_open` fails → `VOICE_NO_MODEL` with the
  engine's error text as the `WM_VOICE_STATUS` detail line.
- Model fine, `ee_mic_open` fails at probe or at start, mic start
  fails, or the mic is removed mid-dictation → `VOICE_NO_MIC`
  (mid-dictation removal flushes the pending final phrase first).
- Every case leaves the rest of the app untouched.

## Threading

One module-owned worker thread runs the microphone loop and every
Eagle Ear engine/dictation call, per the `eagle_ear.h` contract
(one engine per process; engine calls from one thread). The engine
is opened lazily on the first `voice_start_dictation` (with
`ee_warm`), so a voice-ready-but-never-used session costs no model
load. The window thread only calls the four API functions and
receives posted messages.

## What the bench proved, and what it did not

- Proved: the matcher test passes natively (49/49, gcc -std=c17
  -Wall -Wextra, warning-clean); `app/voice.c` and
  `app/voice_match.c` cross-compile warning-clean with the bench
  MinGW (`x86_64-w64-mingw32-gcc-win32`, `-c`).
- Not proved here, awaiting JD's workstation: the Windows runtime
  behavior, a real Eagle Ear model load, and a live microphone.
