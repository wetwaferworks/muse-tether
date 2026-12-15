/* voice_text.h - the voice module's user-facing failure lines,
 * composed as pure functions so they can be unit-tested without
 * Windows (tests/test_voice.c) and shared by every path in
 * voice.c that reports the same failure.
 *
 * The point of these lines is specificity: "voice is off" is not
 * a diagnosis. Each line names what was looked for, where, and
 * the remedy, in the module's own words.
 *
 * Header-only: voice.c and the native test both include it; no
 * build list changes anywhere.
 */
#ifndef MUSE_TETHER_VOICE_TEXT_H
#define MUSE_TETHER_VOICE_TEXT_H

#include <stddef.h>
#include <stdio.h>

/* How loading eagle_ear.dll failed, in stages the user can act
 * on differently. VOICE_DLL_OK is "it loaded"; the other three
 * are distinct remedies (place the file / replace a bad file /
 * replace a wrong or old file), so they get distinct lines. */
typedef enum {
    VOICE_DLL_OK = 0,
    VOICE_DLL_NOT_FOUND,  /* no such file where the app looks */
    VOICE_DLL_LOAD_FAILED,/* file present, Windows refused it */
    VOICE_DLL_INCOMPLETE  /* loaded, but an ee_* export missing */
} VoiceDllStage;

/* Compose the detail line for a DLL failure into buf and return
 * buf. dll_path is the path that was checked (for a bare file
 * name, the path beside the app). missing_export is used only
 * for VOICE_DLL_INCOMPLETE; load_error (a GetLastError value)
 * only for VOICE_DLL_LOAD_FAILED. */
static char *voice_text_dll_detail(VoiceDllStage stage,
                                   const char *dll_path,
                                   const char *missing_export,
                                   unsigned long load_error,
                                   char *buf, size_t cap) {
    if (!buf || cap == 0) return buf;
    if (!dll_path || !*dll_path) dll_path = "eagle_ear.dll";
    switch (stage) {
    case VOICE_DLL_LOAD_FAILED:
        snprintf(buf, cap,
                 "eagle_ear.dll is present at %s but Windows could "
                 "not load it (error %lu). The DLL may be built "
                 "for a different processor, or a runtime it needs "
                 "is missing. Replace it with a current eagle_ear "
                 "build for this PC.",
                 dll_path, load_error);
        break;
    case VOICE_DLL_INCOMPLETE:
        snprintf(buf, cap,
                 "eagle_ear.dll loaded, but it does not export "
                 "%s, so it is not a complete Eagle Ear C build. "
                 "Replace it with the eagle_ear.dll from a current "
                 "eagleear-c build.",
                 missing_export ? missing_export : "an ee_* entry "
                 "point");
        break;
    case VOICE_DLL_NOT_FOUND:
    default:
        snprintf(buf, cap,
                 "eagle_ear.dll was not found (looked for %s). Put "
                 "eagle_ear.dll beside the app, or set voice_dll "
                 "in tether-app.conf, to enable voice.",
                 dll_path);
        break;
    }
    return buf;
}

/* Compose the detail line for a model folder that does not hold
 * a complete model, and return buf. The engine's loader needs a
 * weights file (model_weights.safetensors, or any *.safetensors)
 * and a tokenizer file (a name ending in tokenizer.model); the
 * flags say which are missing. configured is nonzero when the
 * folder came from the voice_model config key, which makes it a
 * wrong-path problem rather than a not-placed problem, and the
 * line says so. */
static char *voice_text_model_detail(int configured, const char *dir,
                                     int missing_weights,
                                     int missing_tokenizer,
                                     char *buf, size_t cap) {
    if (!buf || cap == 0) return buf;
    if (!dir || !*dir) dir = "models\\parakeet-tdt-0.6b-v2";
    const char *missing = "the model files";
    if (missing_weights && missing_tokenizer)
        missing = "model_weights.safetensors and tokenizer.model";
    else if (missing_weights)
        missing = "model_weights.safetensors";
    else if (missing_tokenizer)
        missing = "tokenizer.model";
    if (configured) {
        snprintf(buf, cap,
                 "The model folder set by voice_model in "
                 "tether-app.conf, %s, does not hold a complete "
                 "Eagle Ear model: missing %s. Point voice_model "
                 "at the folder containing the model files, or "
                 "clear it to use the default folder.",
                 dir, missing);
    } else {
        snprintf(buf, cap,
                 "No complete Eagle Ear model in %s: missing %s. "
                 "Put the model files in "
                 "models\\parakeet-tdt-0.6b-v2 beside the app, or "
                 "set voice_model in tether-app.conf to the "
                 "model's folder.",
                 dir, missing);
    }
    return buf;
}

#endif /* MUSE_TETHER_VOICE_TEXT_H */
