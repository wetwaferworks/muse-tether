/* voice_match.h - the voice command matcher, platform-neutral.
 *
 * Part of the voice module (app/voice.c); split into its own
 * translation unit (app/voice_match.c) so the grammar can be unit
 * tested natively (tests/test_voice.c) with no Windows headers in
 * sight. See docs/BUILD-OUT.md section 6 and docs/integration-b.md.
 *
 * Grammar: only a phrase that begins with the wake word (config
 * voice_wake, default "tether") is a command candidate. Commands:
 *   <wake> connect
 *   <wake> disconnect
 *   <wake> run <tool name, spaces for underscores>
 *          (shell exec, repo status, machine status, read journal)
 *   <wake> check for updates
 *   <wake> send
 *   <wake> stop
 * Matching is case-insensitive, collapses runs of whitespace, and
 * tolerates trailing punctuation (and one comma or colon right
 * after the wake word). Anything else is dictation, never a
 * command: the matcher returns 0.
 */
#ifndef MUSE_TETHER_VOICE_MATCH_H
#define MUSE_TETHER_VOICE_MATCH_H

#include <stddef.h>

/* Match phrase against the grammar using the given wake word
 * (NULL or empty wake means the default, "tether"). On a match,
 * returns 1 and writes the action name into action ("connect",
 * "disconnect", "run", "check_for_updates", "send", "stop") and,
 * for "run", the canonical tool name into arg (for example
 * "machine_status"); arg is "" for the other commands. Buffers are
 * always NUL-terminated when their size is nonzero. Returns 0 when
 * the phrase is not a command (it is dictation text). */
int voice_match_command_wake(const char *phrase, const char *wake,
                             char *action, size_t action_len,
                             char *arg, size_t arg_len);

/* voice_match_command with the default wake word, "tether".
 * This is the signature named in docs/BUILD-OUT.md section 6. */
int voice_match_command(const char *phrase,
                        char *action, size_t action_len,
                        char *arg, size_t arg_len);

#endif /* MUSE_TETHER_VOICE_MATCH_H */
