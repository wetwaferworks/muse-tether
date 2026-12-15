/* test_voice_probe.c - Windows-side unit test for the voice
 * module's Eagle Ear probes (app/voice.c): the model-folder
 * completeness probe and the staged DLL-load diagnosis. voice.c
 * is Windows-only, so this test includes it directly, cross-
 * compiles with MinGW, and runs under Wine on the bench (the
 * build check skips the run where no Wine exists).
 *
 * The fixture that matters: a DIRECTORY whose name matches the
 * loader's file patterns (fake.safetensors, a folder literally
 * named model_weights.safetensors) is not a model file. The
 * engine's loader reads regular files; the probe must agree,
 * the way app/settings.c's first-run probe already does, or it
 * reports READY for a folder the engine then refuses to open.
 *
 * Build and run:
 *   x86_64-w64-mingw32-gcc -std=c17 -Wall -Wextra -O2 -I app \
 *       -o test_voice_probe.exe tests/test_voice_probe.c \
 *       app/voice_match.c
 *   wine64 ./test_voice_probe.exe
 * Exit status 0 means every case passed.
 */

#include <stdio.h>
#include <string.h>

/* voice.c reads its config through app/config; the probe paths
 * under test never consult it, so an absent-everything stub is
 * the honest stand-in. */
int mt_config_get(const char *key, char *out, size_t out_len) {
    (void)key;
    if (out && out_len) out[0] = '\0';
    return 0;
}

#include "voice.c"

static int failures = 0;
static int total = 0;

static void check(const char *name, int ok) {
    total++;
    if (ok) {
        printf("PASS %s\n", name);
    } else {
        failures++;
        printf("FAIL %s\n", name);
    }
}

/* ---- fixtures ---- */

static char g_root[1024];

static void make_dir(const char *rel) {
    char path[1200];
    snprintf(path, sizeof path, "%s\\%s", g_root, rel);
    CreateDirectoryA(path, NULL);
}

static void make_file(const char *rel) {
    char path[1200];
    snprintf(path, sizeof path, "%s\\%s", g_root, rel);
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                           NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, "x", 1, &written, NULL);
        CloseHandle(h);
    }
}

static void make_sub_file(const char *dir, const char *name) {
    char rel[1200];
    snprintf(rel, sizeof rel, "%s\\%s", dir, name);
    make_file(rel);
}

static void make_sub_dir(const char *dir, const char *name) {
    char rel[1200];
    snprintf(rel, sizeof rel, "%s\\%s", dir, name);
    make_dir(rel);
}

static void probe(const char *rel, int *mw, int *mt) {
    char path[1200];
    snprintf(path, sizeof path, "%s\\%s", g_root, rel);
    model_dir_missing(path, mw, mt);
}

int main(void) {
    char tmp[1024];
    DWORD n = GetTempPathA((DWORD)sizeof tmp, tmp);
    if (n == 0 || n >= sizeof tmp) {
        printf("FAIL fixture: GetTempPathA\n");
        return 1;
    }
    snprintf(g_root, sizeof g_root, "%smt-voice-probe-%lu", tmp,
             (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(g_root, NULL);

    int mw = -1, mt = -1;

    /* A complete folder: both files present as regular files. */
    make_dir("complete");
    make_sub_file("complete", "model_weights.safetensors");
    make_sub_file("complete", "tokenizer.model");
    probe("complete", &mw, &mt);
    check("complete folder: nothing missing", mw == 0 && mt == 0);

    /* An empty folder: both missing. */
    make_dir("empty");
    probe("empty", &mw, &mt);
    check("empty folder: both missing", mw == 1 && mt == 1);

    /* A directory named like a weights file is not weights. */
    make_dir("weights-masquerade");
    make_sub_dir("weights-masquerade", "fake.safetensors");
    make_sub_file("weights-masquerade", "tokenizer.model");
    probe("weights-masquerade", &mw, &mt);
    check("directory named *.safetensors is not weights",
          mw == 1 && mt == 0);

    /* A directory named exactly like the weights file is not
     * weights either (the exact-name check must not be rescued
     * by the wildcard scan). */
    make_dir("exact-masquerade");
    make_sub_dir("exact-masquerade", "model_weights.safetensors");
    make_sub_file("exact-masquerade", "tokenizer.model");
    probe("exact-masquerade", &mw, &mt);
    check("directory named model_weights.safetensors is not "
          "weights", mw == 1 && mt == 0);

    /* A directory ending in tokenizer.model is not a tokenizer. */
    make_dir("tokenizer-masquerade");
    make_sub_file("tokenizer-masquerade",
                  "model_weights.safetensors");
    make_sub_dir("tokenizer-masquerade", "my-tokenizer.model");
    probe("tokenizer-masquerade", &mw, &mt);
    check("directory ending in tokenizer.model is not a "
          "tokenizer", mw == 0 && mt == 1);

    /* A masquerading directory beside a real file must not hide
     * the file: skipping directories is not license to stop at
     * the first match. */
    make_dir("dir-plus-real");
    make_sub_dir("dir-plus-real", "fake.safetensors");
    make_sub_file("dir-plus-real", "real.safetensors");
    make_sub_file("dir-plus-real", "tokenizer.model");
    probe("dir-plus-real", &mw, &mt);
    check("real weights found past a masquerading directory",
          mw == 0 && mt == 0);

    /* DLL staging: a bare name that does not exist is NOT_FOUND
     * and the checked path names it. */
    int ok = load_eagle_ear("definitely-missing-voice-probe.dll");
    check("missing DLL: load refuses", ok == 0);
    check("missing DLL: stage is NOT_FOUND",
          g_dll_stage == VOICE_DLL_NOT_FOUND);
    check("missing DLL: checked path names the file",
          strstr(g_dll_path,
                 "definitely-missing-voice-probe.dll") != NULL);

    /* DLL staging: a configured name too long to convert to a
     * wide path is still a NOT_FOUND naming that name, not a
     * silent fallthrough with the default file name. Reset the
     * loader statics to their process-start values first, so
     * this case runs the way voice_init's single call does and
     * cannot pass on the previous case's residue. */
    g_dll_stage = VOICE_DLL_OK;
    g_dll_error = 0;
    g_missing_export = NULL;
    snprintf(g_dll_path, sizeof g_dll_path, "%s", "eagle_ear.dll");
    char long_name[1600];
    memset(long_name, 'a', sizeof long_name - 5);
    memcpy(long_name + sizeof long_name - 5, ".dll", 5);
    ok = load_eagle_ear(long_name);
    check("overlong DLL name: load refuses", ok == 0);
    check("overlong DLL name: stage is NOT_FOUND",
          g_dll_stage == VOICE_DLL_NOT_FOUND);
    check("overlong DLL name: checked path names it",
          strncmp(g_dll_path, long_name, 100) == 0);

    printf("test_voice_probe: %d/%d checks passed\n",
           total - failures, total);
    return failures ? 1 : 0;
}
