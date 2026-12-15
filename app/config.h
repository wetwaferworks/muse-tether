/* config.h - the single pen for tether-app.conf.
 *
 * The app configuration file (tether-app.conf in the Muse Tether
 * data directory) is key=value lines with '#' comments. Several
 * modules keep their settings there (self-update's repo_dir, the
 * conversation layer's agent_command, the voice module's wake word),
 * so all reads and writes go through here: a write preserves every
 * other line, comments and unknown keys included. Nobody parses the
 * file privately.
 *
 * Keys in use (docs/BUILD-OUT.md section 8):
 *   repo_dir, agent_command, agent_args, agent_mode,
 *   agent_turn_marker, agent_idle_ms, active_session, voice_wake,
 *   update_restore_connect, minimize_to_tray (on/1/true/yes sends
 *   minimize to the system tray instead of the taskbar; absent or
 *   anything else is the plain taskbar minimize)
 * Phase 3 remote transport keys (docs/CHAT-SPAN.md section 4.2):
 *   agent_transport, remote_target, remote_host, remote_port,
 *   remote_chatd_command
 * The chat pairing token is NOT a key here: it lives only in
 * <data dir>/chat-token.txt (section 4.2).
 */
#ifndef MUSE_TETHER_CONFIG_H
#define MUSE_TETHER_CONFIG_H

#include <stddef.h>

/* Read a key into out (NUL-terminated, UTF-8). Returns 1 when the
 * key is present with a non-empty value. */
int mt_config_get(const char *key, char *out, size_t out_len);

/* Read a key as a long, or def when absent or unparseable. */
long mt_config_get_long(const char *key, long def);

/* Write a key, preserving all other lines of the file. Creates the
 * file (with the standard header) when missing. Returns 1 on
 * success. An empty value removes the key's line. */
int mt_config_set(const char *key, const char *value);

#endif /* MUSE_TETHER_CONFIG_H */
