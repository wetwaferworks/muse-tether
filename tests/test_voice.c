/* test_voice.c - native unit test for the voice command matcher
 * (app/voice_match.c). No Windows headers: the matcher is a pure
 * function over the phrase text.
 *
 * Build and run:
 *   gcc -std=c17 -Wall -Wextra -I app tests/test_voice.c \
 *       app/voice_match.c -o /tmp/test_voice && /tmp/test_voice
 * Exit status 0 means every case passed.
 */

#include <stdio.h>
#include <string.h>

#include "voice_match.h"
#include "voice_text.h"

static int failures = 0;
static int total = 0;

static void expect_match_wake(const char *phrase, const char *wake,
                              const char *want_action,
                              const char *want_arg) {
    char action[64], arg[256];
    total++;
    int got = voice_match_command_wake(phrase, wake, action,
                                       sizeof action, arg, sizeof arg);
    if (!got || strcmp(action, want_action) != 0 ||
        strcmp(arg, want_arg) != 0) {
        failures++;
        printf("FAIL match phrase=\"%s\" wake=\"%s\": got %d "
               "action=\"%s\" arg=\"%s\", want action=\"%s\" "
               "arg=\"%s\"\n",
               phrase, wake ? wake : "(default)", got,
               got ? action : "", got ? arg : "", want_action, want_arg);
    }
}

static void expect_match(const char *phrase, const char *want_action,
                         const char *want_arg) {
    expect_match_wake(phrase, NULL, want_action, want_arg);
}

static void expect_dictation_wake(const char *phrase, const char *wake) {
    char action[64], arg[256];
    total++;
    int got = voice_match_command_wake(phrase, wake, action,
                                       sizeof action, arg, sizeof arg);
    if (got) {
        failures++;
        printf("FAIL dictation phrase=\"%s\" wake=\"%s\": matched "
               "action=\"%s\" arg=\"%s\", want no match\n",
               phrase, wake ? wake : "(default)", action, arg);
    }
}

static void expect_dictation(const char *phrase) {
    expect_dictation_wake(phrase, NULL);
}

/* ---- voice_text.h: the failure lines must say what was looked
 * for, where, and the remedy, and the stages must not blur. ---- */

static void expect_detail(const char *what, const char *line,
                          const char *must_contain,
                          const char *must_not_contain) {
    total++;
    if (!line || !*line || !strstr(line, must_contain) ||
        (must_not_contain && strstr(line, must_not_contain))) {
        failures++;
        printf("FAIL detail %s: line=\"%s\", want contains \"%s\""
               "%s%s%s\n",
               what, line ? line : "(null)", must_contain,
               must_not_contain ? ", want absent \"" : "",
               must_not_contain ? must_not_contain : "",
               must_not_contain ? "\"" : "");
    }
}

static void test_dll_details(void) {
    char buf[1400];

    /* Not found: names the checked path and the remedy. */
    expect_detail("dll not found",
                  voice_text_dll_detail(VOICE_DLL_NOT_FOUND,
                                        "C:\\Apps\\Tether\\"
                                        "eagle_ear.dll",
                                        NULL, 0, buf, sizeof buf),
                  "was not found (looked for "
                  "C:\\Apps\\Tether\\eagle_ear.dll)",
                  "could not load it");

    /* Present but unloadable: a different problem, a different
     * line, carrying the Windows error. */
    expect_detail("dll load failed",
                  voice_text_dll_detail(VOICE_DLL_LOAD_FAILED,
                                        "C:\\Apps\\Tether\\"
                                        "eagle_ear.dll",
                                        NULL, 193, buf, sizeof buf),
                  "could not load it (error 193)",
                  "was not found");

    /* Loaded but wrong: names the missing export. */
    expect_detail("dll incomplete",
                  voice_text_dll_detail(VOICE_DLL_INCOMPLETE,
                                        "C:\\Apps\\Tether\\"
                                        "eagle_ear.dll",
                                        "ee_dictation_new", 0,
                                        buf, sizeof buf),
                  "does not export ee_dictation_new",
                  "was not found");
}

static void test_model_details(void) {
    char buf[1400];

    /* A configured folder missing only the tokenizer is a
     * wrong-path report, and must not claim the weights are
     * missing too. */
    expect_detail("model configured, tokenizer missing",
                  voice_text_model_detail(1, "D:\\models\\mine",
                                          0, 1, buf, sizeof buf),
                  "voice_model in tether-app.conf, "
                  "D:\\models\\mine, does not hold a complete",
                  "model_weights");
    expect_detail("model configured, tokenizer named",
                  voice_text_model_detail(1, "D:\\models\\mine",
                                          0, 1, buf, sizeof buf),
                  "missing tokenizer.model", NULL);

    /* The default placement, both files missing: names the
     * folder beside the app and both files. */
    expect_detail("model default, both missing",
                  voice_text_model_detail(0,
                                          "C:\\Apps\\Tether\\"
                                          "models\\"
                                          "parakeet-tdt-0.6b-v2",
                                          1, 1, buf, sizeof buf),
                  "missing model_weights.safetensors and "
                  "tokenizer.model",
                  NULL);
    expect_detail("model default, remedy",
                  voice_text_model_detail(0,
                                          "C:\\Apps\\Tether\\"
                                          "models\\"
                                          "parakeet-tdt-0.6b-v2",
                                          1, 1, buf, sizeof buf),
                  "models\\parakeet-tdt-0.6b-v2 beside the app",
                  NULL);

    /* Weights only: the tokenizer must not be blamed. */
    expect_detail("model default, weights missing",
                  voice_text_model_detail(0,
                                          "C:\\Apps\\Tether\\"
                                          "models\\"
                                          "parakeet-tdt-0.6b-v2",
                                          1, 0, buf, sizeof buf),
                  "missing model_weights.safetensors.",
                  "and tokenizer.model");
}

int main(void) {
    /* Every command in the grammar. */
    expect_match("tether connect", "connect", "");
    expect_match("tether disconnect", "disconnect", "");
    expect_match("tether send", "send", "");
    expect_match("tether stop", "stop", "");
    expect_match("tether check for updates", "check_for_updates", "");

    /* Tool-name mapping: spaces the user speaks, underscores the
     * tether client uses. */
    expect_match("tether run shell exec", "run", "shell_exec");
    expect_match("tether run repo status", "run", "repo_status");
    expect_match("tether run machine status", "run", "machine_status");
    expect_match("tether run read journal", "run", "read_journal");

    /* The wake word is required: a bare command is dictation. */
    expect_dictation("connect");
    expect_dictation("disconnect");
    expect_dictation("send");
    expect_dictation("stop");
    expect_dictation("check for updates");
    expect_dictation("run machine status");
    expect_dictation("please tether connect"); /* wake not at start */
    expect_dictation("tethered connect");      /* wake only a prefix */
    expect_dictation("tether");                /* wake alone */

    /* Case tolerance. */
    expect_match("Tether Connect", "connect", "");
    expect_match("TETHER RUN MACHINE STATUS", "run", "machine_status");
    expect_match("TeThEr ChEcK fOr UpDaTeS", "check_for_updates", "");

    /* Punctuation and whitespace tolerance. */
    expect_match("tether connect.", "connect", "");
    expect_match("tether send!", "send", "");
    expect_match("tether stop?", "stop", "");
    expect_match("tether, disconnect", "disconnect", "");
    expect_match("tether: stop", "stop", "");
    expect_match("  tether   check   for   updates  ",
                 "check_for_updates", "");
    expect_match("tether run machine status.", "run", "machine_status");

    /* Near misses that must NOT match. */
    expect_dictation("tether connect now");
    expect_dictation("tether disconnect please");
    expect_dictation("tether send it");
    expect_dictation("tether stoppage");
    expect_dictation("tether check updates");
    expect_dictation("tether check for update");
    expect_dictation("tether run");
    expect_dictation("tether run the machine status");
    expect_dictation("tether run machine");
    expect_dictation("tether run shell");
    expect_dictation("tether run machine status now");
    expect_dictation("tether runs machine status");
    expect_dictation("tether connect disconnect");

    /* Ordinary dictation that merely contains command words. */
    expect_dictation("what time does the tether connect to the server");
    expect_dictation("send the email to tether support");
    expect_dictation("");

    /* NULL phrase is dictation (no match), never a crash. */
    {
        char action[64], arg[256];
        total++;
        if (voice_match_command(NULL, action, sizeof action,
                                arg, sizeof arg) != 0) {
            failures++;
            printf("FAIL: NULL phrase matched\n");
        }
    }

    /* A configured wake word replaces the default. */
    expect_match_wake("computer connect", "computer", "connect", "");
    expect_match_wake("Computer run repo status", "computer",
                      "run", "repo_status");
    expect_dictation_wake("tether connect", "computer");
    expect_dictation_wake("computer says connect", "computer");

    /* The status detail lines (voice_text.h). */
    test_dll_details();
    test_model_details();

    printf("test_voice: %d/%d passed\n", total - failures, total);
    return failures ? 1 : 0;
}
