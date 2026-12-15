/* voice.c - see voice.h.
 *
 * Eagle Ear C is loaded at runtime from eagle_ear.dll (the DLL
 * file name eagleear-c's own build produces: build.bat step 5,
 * bin\eagle_ear.dll). The ee_* prototypes below are declared here
 * following the published header include/eagle_ear.h; nothing from
 * that repository is included or linked. Config key voice_dll
 * overrides the DLL name/path.
 *
 * One worker thread owns every Eagle Ear handle and call (engine,
 * dictation, and microphone alike), honoring the header's contract:
 * one engine per process, engine calls from one thread. The engine
 * is opened lazily on the first voice_start_dictation.
 */

#include "voice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "voice_text.h"

/* ---- Eagle Ear ABI, declared following include/eagle_ear.h ---- */

typedef struct ee_engine ee_engine;
typedef struct ee_dictation ee_dictation;
typedef struct ee_mic ee_mic;
typedef void (*ee_event_fn)(const char *kind, int seg,
                            const char *text, void *user);

typedef const char *(*fn_ee_resolve_model_dir)(const char *arg,
                                               char *buf, int cap);
typedef ee_engine *(*fn_ee_open)(const char *model_dir, int threads,
                                 char *err, int errlen);
typedef void (*fn_ee_close)(ee_engine *e);
typedef void (*fn_ee_warm)(ee_engine *e);
typedef ee_dictation *(*fn_ee_dictation_new)(ee_engine *e,
                                             ee_event_fn fn, void *user);
typedef void (*fn_ee_dictation_push)(ee_dictation *d,
                                     const float *pcm16k_mono, int n);
typedef void (*fn_ee_dictation_step)(ee_dictation *d);
typedef void (*fn_ee_dictation_stop)(ee_dictation *d);
typedef void (*fn_ee_dictation_free)(ee_dictation *d);
typedef ee_mic *(*fn_ee_mic_open)(char *err, int errlen);
typedef int (*fn_ee_mic_start)(ee_mic *m);
typedef int (*fn_ee_mic_read)(ee_mic *m, float *dst, int cap);
typedef void (*fn_ee_mic_stop)(ee_mic *m);
typedef void (*fn_ee_mic_close)(ee_mic *m);

typedef struct {
    fn_ee_resolve_model_dir resolve_model_dir;
    fn_ee_open open;
    fn_ee_close close;
    fn_ee_warm warm;
    fn_ee_dictation_new dictation_new;
    fn_ee_dictation_push dictation_push;
    fn_ee_dictation_step dictation_step;
    fn_ee_dictation_stop dictation_stop;
    fn_ee_dictation_free dictation_free;
    fn_ee_mic_open mic_open;
    fn_ee_mic_start mic_start;
    fn_ee_mic_read mic_read;
    fn_ee_mic_stop mic_stop;
    fn_ee_mic_close mic_close;
} EeApi;

static EeApi g_ee;
static HMODULE g_dll = NULL;
static HWND g_notify = NULL;
static HANDLE g_thread = NULL;
static HANDLE g_wake_event = NULL;
static volatile LONG g_status = VOICE_ABSENT;
static volatile LONG g_cmd = 0;
static char g_wake[128] = "tether";
static char g_model_arg[1024] = "";

/* The specific failure line posted with the current status (the
 * detail of the last WM_VOICE_STATUS), kept so voice_status_
 * detail() can hand it to surfaces that poll instead of taking
 * the message. Double-buffered: the writer fills the inactive
 * buffer, then flips the index, so a reader never sees a
 * half-written line. */
static char g_detail_buf[2][1400];
static volatile LONG g_detail_idx = 0;

/* The model directory the worker's probe resolved, for
 * voice_model_dir(). Written once by the probe before it posts
 * its first status. */
static char g_model_dir[1024] = "";

/* The staged outcome of the last load_eagle_ear attempt, so the
 * absent report can say which stage failed (voice_text.h). */
static VoiceDllStage g_dll_stage = VOICE_DLL_OK;
static unsigned long g_dll_error = 0;
static const char *g_missing_export = NULL;
static char g_dll_path[1200] = "eagle_ear.dll";

enum { CMD_NONE = 0, CMD_START = 1, CMD_STOP = 2, CMD_QUIT = 3 };

/* ---- posting helpers (payloads are heap; the window frees) ---- */

static char *dup_text(const char *text) {
    if (!text) return NULL;
    size_t n = strlen(text) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, text, n);
    return p;
}

static void post_text(UINT msg, const char *text) {
    char *p = dup_text(text);
    if (!p || !g_notify) {
        free(p);
        return;
    }
    if (!PostMessage(g_notify, msg, 0, (LPARAM)p)) free(p);
}

static void post_status(VoiceStatus status, const char *detail) {
    char *p = detail ? dup_text(detail) : NULL;
    if (detail && !p) return; /* out of memory: skip rather than lie */
    InterlockedExchange(&g_status, (LONG)status);
    /* Record the line for voice_status_detail(): fill the
     * inactive buffer, then flip. A NULL detail clears it, so the
     * recorded line always belongs to the current status. */
    LONG next = g_detail_idx ^ 1;
    if (detail)
        snprintf(g_detail_buf[next], sizeof g_detail_buf[next],
                 "%s", detail);
    else
        g_detail_buf[next][0] = '\0';
    InterlockedExchange(&g_detail_idx, next);
    if (!g_notify) {
        free(p);
        return;
    }
    if (!PostMessage(g_notify, WM_VOICE_STATUS, (WPARAM)status,
                     (LPARAM)p))
        free(p);
}

/* ---- dictation events (worker thread, via ee_dictation_new) ---- */

static void voice_on_event(const char *kind, int seg,
                           const char *text, void *user) {
    (void)seg;
    (void)user;
    if (!kind) return;
    if (strcmp(kind, "PARTIAL") == 0) {
        if (text && *text) post_text(WM_VOICE_PARTIAL, text);
    } else if (strcmp(kind, "FINAL") == 0) {
        if (!text || !*text) return; /* dropped filler: nothing said */
        char action[32], arg[128];
        if (voice_match_command_wake(text, g_wake, action,
                                     sizeof action, arg, sizeof arg)) {
            VoiceCommand *cmd =
                (VoiceCommand *)malloc(sizeof *cmd);
            if (!cmd) { /* fall back to dictation rather than lose it */
                post_text(WM_VOICE_FINAL, text);
                return;
            }
            memset(cmd, 0, sizeof *cmd);
            snprintf(cmd->action, sizeof cmd->action, "%s", action);
            snprintf(cmd->arg, sizeof cmd->arg, "%s", arg);
            snprintf(cmd->phrase, sizeof cmd->phrase, "%s", text);
            if (!g_notify || !PostMessage(g_notify, WM_VOICE_COMMAND,
                                          0, (LPARAM)cmd))
                free(cmd);
        } else {
            post_text(WM_VOICE_FINAL, text);
        }
    } else if (strcmp(kind, "ERROR") == 0) {
        /* One plain line the window can card; the status itself
         * does not change (dictation continues). */
        post_status(voice_status(), (text && *text)
                      ? text
                      : "The speech engine reported an error.");
    }
    /* STAT events are engine diagnostics; the module ignores them. */
}

/* ---- worker thread: every ee_* call happens here ---- */

/* Does dir contain a file with this name? */
static int dir_has_file(const char *dir, const char *name) {
    char path[1200];
    size_t n = strlen(dir);
    const char *sep =
        (n > 0 && (dir[n - 1] == '\\' || dir[n - 1] == '/')) ? "" : "\\";
    if (snprintf(path, sizeof path, "%s%s%s", dir, sep, name) >=
        (int)sizeof path)
        return 0;
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES &&
           !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

/* Does dir hold a regular file whose name matches the given
 * FindFirstFile pattern? Directory entries whose names match
 * are skipped, and the scan continues past them: a folder named
 * fake.safetensors is not weights, and its presence must not
 * hide a real file behind it either. This is the same rule
 * app/settings.c's first-run probe applies (its
 * dir_has_file_ending), so the two probes cannot disagree
 * about a folder. */
static int dir_has_matching_file(const char *dir,
                                 const char *pattern) {
    char pat[1200];
    size_t n = strlen(dir);
    const char *sep =
        (n > 0 && (dir[n - 1] == '\\' || dir[n - 1] == '/'))
            ? "" : "\\";
    if (snprintf(pat, sizeof pat, "%s%s%s", dir, sep, pattern) >=
        (int)sizeof pat)
        return 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            found = 1;
            break;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

/* The engine's loader (eagleear-c core/model.c) takes its
 * weights from model_weights.safetensors, or any *.safetensors
 * in the folder, and also requires a tokenizer file whose name
 * ends in tokenizer.model. The probe checks exactly what the
 * loader will look for, so READY never promises a load that
 * fails, and NO_MODEL names the file that is actually missing. */
static int model_dir_missing(const char *dir, int *missing_weights,
                             int *missing_tokenizer) {
    int weights = dir_has_file(dir, "model_weights.safetensors") ||
                  dir_has_matching_file(dir, "*.safetensors");
    *missing_weights = !weights;
    /* The loader's tokenizer lookup is also a suffix match (any
     * name ending in tokenizer.model), so check both ways. */
    int tokenizer = dir_has_file(dir, "tokenizer.model") ||
                    dir_has_matching_file(dir, "*tokenizer.model");
    *missing_tokenizer = !tokenizer;
    return *missing_weights || *missing_tokenizer;
}

/* The app executable's directory (ANSI, matching the engine's
 * own path handling), or "" when it cannot be determined. */
static void exe_dir_a(char *buf, size_t cap) {
    char full[1024];
    DWORD n = GetModuleFileNameA(NULL, full, (DWORD)sizeof full);
    if (n == 0 || n >= sizeof full) {
        if (cap) buf[0] = '\0';
        return;
    }
    char *slash = strrchr(full, '\\');
    if (slash) *slash = '\0';
    else full[0] = '\0';
    snprintf(buf, cap, "%s", full);
}

static DWORD WINAPI voice_worker(void *unused) {
    (void)unused;
    char err[512];
    char model_dir[1024];
    model_dir[0] = '\0';
    int configured = g_model_arg[0] != '\0';
    int missing_weights = 1, missing_tokenizer = 1;
    int model_missing;

    /* Choose the model directory. A configured voice_model wins
     * outright. Otherwise the folder beside the app is tried
     * first: the engine's own default (models\parakeet-tdt-
     * 0.6b-v2) is relative to the process working directory,
     * which is not always the app folder (a shortcut's Start in,
     * a scheduled launch), and a model correctly placed beside
     * the app must be found regardless. Only when the beside-
     * the-app folder holds no complete model does the engine's
     * own resolution run (EAGLE_EAR_MODEL / PARAKEET_MODEL,
     * eagle-ear-model.txt beside the exe, then its default). */
    if (configured) {
        snprintf(model_dir, sizeof model_dir, "%s", g_model_arg);
        model_missing = model_dir_missing(model_dir,
                                          &missing_weights,
                                          &missing_tokenizer);
    } else {
        char edir[1024], candidate[1200];
        exe_dir_a(edir, sizeof edir);
        if (edir[0])
            snprintf(candidate, sizeof candidate,
                     "%s\\models\\parakeet-tdt-0.6b-v2", edir);
        else
            candidate[0] = '\0';
        if (candidate[0] &&
            !model_dir_missing(candidate, &missing_weights,
                               &missing_tokenizer)) {
            snprintf(model_dir, sizeof model_dir, "%s", candidate);
            model_missing = 0;
        } else {
            g_ee.resolve_model_dir(NULL, model_dir,
                                   (int)sizeof model_dir);
            model_missing = model_dir_missing(model_dir,
                                              &missing_weights,
                                              &missing_tokenizer);
        }
    }
    snprintf(g_model_dir, sizeof g_model_dir, "%s", model_dir);

    /* Startup probe: model first (its absence is the common case),
     * then a microphone open/close. The engine itself stays closed
     * until the first dictation. */
    int model_ok = model_dir[0] && !model_missing;
    char model_detail[1400];
    model_detail[0] = '\0';
    if (!model_ok) {
        voice_text_model_detail(configured, model_dir,
                                missing_weights, missing_tokenizer,
                                model_detail, sizeof model_detail);
        post_status(VOICE_NO_MODEL, model_detail);
    } else {
        err[0] = '\0';
        ee_mic *probe = g_ee.mic_open(err, (int)sizeof err);
        if (!probe) {
            post_status(VOICE_NO_MIC, err[0] ? err : NULL);
        } else {
            g_ee.mic_close(probe);
            post_status(VOICE_READY, NULL);
        }
    }

    ee_engine *engine = NULL;
    ee_dictation *dict = NULL;
    ee_mic *mic = NULL;
    int listening = 0;
    float pcm[4096];

    for (;;) {
        WaitForSingleObject(g_wake_event, listening ? 10 : INFINITE);
        LONG cmd = InterlockedExchange(&g_cmd, CMD_NONE);
        if (cmd == CMD_QUIT) break;

        if (cmd == CMD_START && !listening) {
            if (!model_ok) {
                post_status(VOICE_NO_MODEL,
                            model_detail[0] ? model_detail : NULL);
            } else if (!engine) {
                err[0] = '\0';
                engine = g_ee.open(model_dir, 0, err, (int)sizeof err);
                if (!engine) {
                    /* The model folder is there but will not load:
                     * reported as NO_MODEL with the engine's own
                     * words as the detail line. */
                    post_status(VOICE_NO_MODEL,
                                err[0] ? err
                                       : "The speech model could "
                                         "not be loaded.");
                }
            }
            if (engine && model_ok) {
                if (!dict) {
                    g_ee.warm(engine);
                    dict = g_ee.dictation_new(engine, voice_on_event,
                                              NULL);
                }
                if (!dict) {
                    /* The engine opened but dictation would not
                     * start: not a microphone problem, and the
                     * report must not call it one. */
                    post_status(VOICE_READY,
                                "The speech engine loaded the model "
                                "but could not start a dictation "
                                "session. Restart the app and try "
                                "again.");
                } else {
                    err[0] = '\0';
                    mic = g_ee.mic_open(err, (int)sizeof err);
                    if (!mic) {
                        post_status(VOICE_NO_MIC,
                                    err[0] ? err
                                           : "No microphone is "
                                             "available.");
                    } else if (g_ee.mic_start(mic) != 0) {
                        g_ee.mic_close(mic);
                        mic = NULL;
                        post_status(VOICE_NO_MIC,
                                    "The microphone could not be "
                                    "started.");
                    } else {
                        listening = 1;
                        post_status(VOICE_LISTENING, NULL);
                    }
                }
            }
        } else if (cmd == CMD_STOP && listening) {
            g_ee.dictation_stop(dict); /* flushes the final phrase */
            g_ee.mic_stop(mic);
            g_ee.mic_close(mic);
            mic = NULL;
            listening = 0;
            post_status(VOICE_READY, NULL);
        }

        if (listening) {
            int n = g_ee.mic_read(mic, pcm, 4096);
            if (n > 0) {
                g_ee.dictation_push(dict, pcm, n);
                g_ee.dictation_step(dict);
            } else if (n < 0) {
                g_ee.dictation_stop(dict);
                g_ee.mic_stop(mic);
                g_ee.mic_close(mic);
                mic = NULL;
                listening = 0;
                post_status(VOICE_NO_MIC,
                            "The microphone was disconnected.");
            }
        }
    }

    if (mic) {
        g_ee.mic_stop(mic);
        g_ee.mic_close(mic);
    }
    if (dict) g_ee.dictation_free(dict);
    if (engine) g_ee.close(engine);
    return 0;
}

/* ---- DLL loading ---- */

static int load_fn(HMODULE dll, const char *name, void *out) {
    FARPROC p = GetProcAddress(dll, name);
    if (!p) return 0;
    memcpy(out, &p, sizeof p);
    return 1;
}

/* Load eagle_ear.dll and resolve the entry points the module
 * uses. Failure is staged into g_dll_stage (voice_text.h): not
 * found, present but unloadable, or loaded but missing an
 * export are three different problems with three different
 * remedies, and voice_init reports them differently. The path
 * checked for a bare file name is the one beside the app
 * executable, the documented placement. */
static int load_eagle_ear(const char *dll_name_utf8) {
    wchar_t wide[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, dll_name_utf8, -1, wide,
                            (int)(sizeof wide / sizeof wide[0])) <= 0) {
        /* The configured name cannot even be rendered as a wide
         * path (an overlong voice_dll value). Stage it as the
         * not-found it is, naming the configured name, instead of
         * falling through with the stage still at its VOICE_DLL_OK
         * initial value and g_dll_path holding the default name. */
        g_dll_stage = VOICE_DLL_NOT_FOUND;
        g_dll_error = 0;
        g_missing_export = NULL;
        snprintf(g_dll_path, sizeof g_dll_path, "%s", dll_name_utf8);
        return 0;
    }

    /* The checked path: the name itself when it carries a path,
     * otherwise the name beside the app executable. */
    wchar_t checked[1024];
    if (wcschr(wide, L'\\') || wcschr(wide, L'/') ||
        wcschr(wide, L':')) {
        wcsncpy(checked, wide, 1023);
        checked[1023] = L'\0';
    } else {
        wchar_t exe[1024];
        DWORD n = GetModuleFileNameW(NULL, exe,
                                     (DWORD)(sizeof exe /
                                             sizeof exe[0]));
        wchar_t *slash = (n > 0) ? wcsrchr(exe, L'\\') : NULL;
        if (slash) {
            slash[1] = L'\0';
            _snwprintf(checked, 1024, L"%s%s", exe, wide);
            checked[1023] = L'\0';
        } else {
            wcsncpy(checked, wide, 1023);
            checked[1023] = L'\0';
        }
    }
    WideCharToMultiByte(CP_UTF8, 0, checked, -1, g_dll_path,
                        (int)sizeof g_dll_path, NULL, NULL);
    int present =
        GetFileAttributesW(checked) != INVALID_FILE_ATTRIBUTES;

    g_dll_stage = VOICE_DLL_OK;
    g_dll_error = 0;
    g_missing_export = NULL;
    g_dll = LoadLibraryW(wide);
    if (!g_dll) {
        g_dll_error = GetLastError();
        g_dll_stage = (present ||
                       g_dll_error == ERROR_BAD_EXE_FORMAT)
                          ? VOICE_DLL_LOAD_FAILED
                          : VOICE_DLL_NOT_FOUND;
        return 0;
    }
    const struct { const char *name; void *slot; } exports[] = {
        { "ee_resolve_model_dir", &g_ee.resolve_model_dir },
        { "ee_open", &g_ee.open },
        { "ee_close", &g_ee.close },
        { "ee_warm", &g_ee.warm },
        { "ee_dictation_new", &g_ee.dictation_new },
        { "ee_dictation_push", &g_ee.dictation_push },
        { "ee_dictation_step", &g_ee.dictation_step },
        { "ee_dictation_stop", &g_ee.dictation_stop },
        { "ee_dictation_free", &g_ee.dictation_free },
        { "ee_mic_open", &g_ee.mic_open },
        { "ee_mic_start", &g_ee.mic_start },
        { "ee_mic_read", &g_ee.mic_read },
        { "ee_mic_stop", &g_ee.mic_stop },
        { "ee_mic_close", &g_ee.mic_close },
    };
    for (size_t i = 0; i < sizeof exports / sizeof exports[0]; i++) {
        if (!load_fn(g_dll, exports[i].name, exports[i].slot)) {
            g_missing_export = exports[i].name;
            g_dll_stage = VOICE_DLL_INCOMPLETE;
            FreeLibrary(g_dll);
            g_dll = NULL;
            memset(&g_ee, 0, sizeof g_ee);
            return 0;
        }
    }
    return 1;
}

/* ---- public API ---- */

int voice_init(HWND notify) {
    if (g_thread || g_dll) return 0; /* already initialized */
    g_notify = notify;

    char value[1024];
    if (mt_config_get("voice_wake", value, sizeof value))
        snprintf(g_wake, sizeof g_wake, "%s", value);
    g_model_arg[0] = '\0';
    if (mt_config_get("voice_model", value, sizeof value))
        snprintf(g_model_arg, sizeof g_model_arg, "%s", value);
    const char *dll_name = "eagle_ear.dll";
    char dll_buf[1024];
    if (mt_config_get("voice_dll", dll_buf, sizeof dll_buf))
        dll_name = dll_buf;

    if (!load_eagle_ear(dll_name)) {
        char detail[1400];
        post_status(VOICE_ABSENT,
                    voice_text_dll_detail(g_dll_stage, g_dll_path,
                                          g_missing_export,
                                          g_dll_error, detail,
                                          sizeof detail));
        return 0;
    }
    g_wake_event = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!g_wake_event) {
        FreeLibrary(g_dll);
        g_dll = NULL;
        post_status(VOICE_ABSENT,
                    "Voice could not start its worker (an event "
                    "handle could not be created). Restart the "
                    "app; if it persists, the PC may be low on "
                    "resources.");
        return 0;
    }
    g_thread = CreateThread(NULL, 0, voice_worker, NULL, 0, NULL);
    if (!g_thread) {
        CloseHandle(g_wake_event);
        g_wake_event = NULL;
        FreeLibrary(g_dll);
        g_dll = NULL;
        post_status(VOICE_ABSENT,
                    "Voice could not start its worker thread. "
                    "Restart the app; if it persists, the PC may "
                    "be low on resources.");
        return 0;
    }
    return 1;
}

void voice_shutdown(void) {
    if (g_thread) {
        InterlockedExchange(&g_cmd, CMD_QUIT);
        SetEvent(g_wake_event);
        if (WaitForSingleObject(g_thread, 10000) == WAIT_OBJECT_0) {
            CloseHandle(g_thread);
            CloseHandle(g_wake_event);
            if (g_dll) FreeLibrary(g_dll);
        }
        /* If the worker did not stop in time, the handles and the
         * DLL are deliberately left loaded rather than freed under
         * a running thread; the process is on its way out. */
        g_thread = NULL;
        g_wake_event = NULL;
        g_dll = NULL;
    }
    g_notify = NULL;
    InterlockedExchange(&g_status, VOICE_ABSENT);
}

void voice_start_dictation(void) {
    if (!g_thread) {
        /* Absent: re-post the status, with its specific failure
         * line, so the window can card why. */
        post_status(voice_status(), voice_status_detail());
        return;
    }
    if (voice_status() == VOICE_LISTENING) return;
    InterlockedExchange(&g_cmd, CMD_START);
    SetEvent(g_wake_event);
}

void voice_stop_dictation(void) {
    if (!g_thread) return;
    if (voice_status() != VOICE_LISTENING) return;
    InterlockedExchange(&g_cmd, CMD_STOP);
    SetEvent(g_wake_event);
}

VoiceStatus voice_status(void) {
    return (VoiceStatus)g_status;
}

const char *voice_status_detail(void) {
    const char *d = g_detail_buf[g_detail_idx];
    return d[0] ? d : NULL;
}

const char *voice_model_dir(void) {
    return g_model_dir;
}

const char *voice_status_text(VoiceStatus status) {
    switch (status) {
    case VOICE_ABSENT:
        return "Voice is off: eagle_ear.dll could not be loaded. "
               "Put eagle_ear.dll beside the app, or set voice_dll "
               "in tether-app.conf, to enable dictation.";
    case VOICE_NO_MODEL:
        return "Voice is off: the Eagle Ear speech model was not "
               "found. Put the Parakeet model files "
               "(model_weights.safetensors and tokenizer.model) "
               "in models\\parakeet-tdt-0.6b-v2 beside the app, or "
               "set voice_model in tether-app.conf.";
    case VOICE_NO_MIC:
        return "Voice is off: no microphone is available. Connect "
               "a microphone and try the Mic button again.";
    case VOICE_LISTENING:
        return "Listening. Speak now; your words land in the input "
               "box and nothing is sent until you press Send. "
               "Click Mic again to stop.";
    case VOICE_READY:
    default:
        return "Voice is ready. Click the Mic button or press "
               "Ctrl+Alt+Space to start dictation; click again "
               "to stop.";
    }
}
