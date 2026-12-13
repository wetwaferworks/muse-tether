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

static int model_dir_has_weights(const char *dir) {
    char path[1200];
    size_t n = strlen(dir);
    const char *sep =
        (n > 0 && (dir[n - 1] == '\\' || dir[n - 1] == '/')) ? "" : "\\";
    if (snprintf(path, sizeof path, "%s%smodel_weights.safetensors",
                 dir, sep) >= (int)sizeof path)
        return 0;
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static DWORD WINAPI voice_worker(void *unused) {
    (void)unused;
    char err[512];
    char model_dir[1024];
    model_dir[0] = '\0';
    g_ee.resolve_model_dir(g_model_arg[0] ? g_model_arg : NULL,
                           model_dir, (int)sizeof model_dir);

    /* Startup probe: model first (its absence is the common case),
     * then a microphone open/close. The engine itself stays closed
     * until the first dictation. */
    int model_ok = model_dir[0] && model_dir_has_weights(model_dir);
    if (!model_ok) {
        post_status(VOICE_NO_MODEL, NULL);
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
                post_status(VOICE_NO_MODEL, NULL);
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
                err[0] = '\0';
                mic = dict ? g_ee.mic_open(err, (int)sizeof err) : NULL;
                if (!mic) {
                    post_status(VOICE_NO_MIC,
                                err[0] ? err
                                       : "No microphone is available.");
                } else if (g_ee.mic_start(mic) != 0) {
                    g_ee.mic_close(mic);
                    mic = NULL;
                    post_status(VOICE_NO_MIC,
                                "The microphone could not be started.");
                } else {
                    listening = 1;
                    post_status(VOICE_LISTENING, NULL);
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

static int load_eagle_ear(const char *dll_name_utf8) {
    wchar_t wide[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, dll_name_utf8, -1, wide,
                            (int)(sizeof wide / sizeof wide[0])) <= 0)
        return 0;
    g_dll = LoadLibraryW(wide);
    if (!g_dll) return 0;
    int ok =
        load_fn(g_dll, "ee_resolve_model_dir", &g_ee.resolve_model_dir) &&
        load_fn(g_dll, "ee_open", &g_ee.open) &&
        load_fn(g_dll, "ee_close", &g_ee.close) &&
        load_fn(g_dll, "ee_warm", &g_ee.warm) &&
        load_fn(g_dll, "ee_dictation_new", &g_ee.dictation_new) &&
        load_fn(g_dll, "ee_dictation_push", &g_ee.dictation_push) &&
        load_fn(g_dll, "ee_dictation_step", &g_ee.dictation_step) &&
        load_fn(g_dll, "ee_dictation_stop", &g_ee.dictation_stop) &&
        load_fn(g_dll, "ee_dictation_free", &g_ee.dictation_free) &&
        load_fn(g_dll, "ee_mic_open", &g_ee.mic_open) &&
        load_fn(g_dll, "ee_mic_start", &g_ee.mic_start) &&
        load_fn(g_dll, "ee_mic_read", &g_ee.mic_read) &&
        load_fn(g_dll, "ee_mic_stop", &g_ee.mic_stop) &&
        load_fn(g_dll, "ee_mic_close", &g_ee.mic_close);
    if (!ok) {
        FreeLibrary(g_dll);
        g_dll = NULL;
        memset(&g_ee, 0, sizeof g_ee);
        return 0;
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
        post_status(VOICE_ABSENT, NULL);
        return 0;
    }
    g_wake_event = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!g_wake_event) {
        FreeLibrary(g_dll);
        g_dll = NULL;
        post_status(VOICE_ABSENT, NULL);
        return 0;
    }
    g_thread = CreateThread(NULL, 0, voice_worker, NULL, 0, NULL);
    if (!g_thread) {
        CloseHandle(g_wake_event);
        g_wake_event = NULL;
        FreeLibrary(g_dll);
        g_dll = NULL;
        post_status(VOICE_ABSENT, NULL);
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
        /* Absent: re-post the status so the window can card why. */
        if (g_notify)
            PostMessage(g_notify, WM_VOICE_STATUS,
                        (WPARAM)voice_status(), 0);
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

const char *voice_status_text(VoiceStatus status) {
    switch (status) {
    case VOICE_ABSENT:
        return "Voice is off: eagle_ear.dll was not found. Put "
               "eagle_ear.dll beside the app, or set voice_dll in "
               "tether-app.conf, to enable dictation.";
    case VOICE_NO_MODEL:
        return "Voice is off: the Eagle Ear speech model was not "
               "found. Place the model in "
               "models\\parakeet-tdt-0.6b-v2, or set voice_model in "
               "tether-app.conf.";
    case VOICE_NO_MIC:
        return "Voice is off: no microphone is available. Connect "
               "a microphone and try the Mic button again.";
    case VOICE_LISTENING:
        return "Listening. Speak now; your words land in the input "
               "box and nothing is sent until you press Send.";
    case VOICE_READY:
    default:
        return "Voice is ready. Press the Mic button or "
               "Ctrl+Alt+Space and speak.";
    }
}
