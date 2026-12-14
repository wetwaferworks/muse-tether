#define _POSIX_C_SOURCE 200809L
/* config.c - see config.h. Validation fails closed and in plain
 * language (section 5.3): an unparseable file stops the bridge; a
 * missing required key for one leg disables that leg with a
 * journaled reason while the other leg still runs. */
#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int bridge_is_ipv4(const char *host) {
    if (!host || !*host) return 0;
    int parts = 0;
    const char *p = host;
    while (*p) {
        if (!isdigit((unsigned char)*p)) return 0;
        int val = 0, digits = 0;
        while (isdigit((unsigned char)*p)) { val = val * 10 + (*p - '0'); digits++; p++; }
        if (digits == 0 || digits > 3 || val > 255) return 0;
        parts++;
        if (*p == '.') { p++; if (parts == 4) return 0; }
        else if (*p) return 0;
    }
    return parts == 4;
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r' || s[n-1] == '\n')) s[--n] = '\0';
    size_t i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

static void set_str(char *dst, size_t len, const char *src) {
    snprintf(dst, len, "%s", src ? src : "");
}

static void join(char *dst, size_t len, const char *a, const char *b) {
    dst[0] = '\0';
    strncat(dst, a, len - 1);
    strncat(dst, "/", len - strlen(dst) - 1);
    strncat(dst, b, len - strlen(dst) - 1);
}

int bridge_config_load(BridgeConfig *cfg, const char *conf_path) {
    memset(cfg, 0, sizeof *cfg);
    const char *home = getenv("MUSE_TETHER_BRIDGE_HOME");
    if (home && *home) {
        set_str(cfg->data_dir, sizeof cfg->data_dir, home);
    } else {
        const char *h = getenv("HOME");
        snprintf(cfg->data_dir, sizeof cfg->data_dir, "%s/.muse-tether-bridge", h ? h : ".");
    }
    if (conf_path && *conf_path) set_str(cfg->conf_path, sizeof cfg->conf_path, conf_path);
    else join(cfg->conf_path, sizeof cfg->conf_path, cfg->data_dir, "bridge.conf");
    /* If an explicit conf path was given, its directory is the data dir
     * unless the env already named one. */
    if (conf_path && *conf_path && !(home && *home)) {
        const char *slash = strrchr(cfg->conf_path, '/');
        if (slash && slash != cfg->conf_path)
            snprintf(cfg->data_dir, sizeof cfg->data_dir, "%.*s", (int)(slash - cfg->conf_path), cfg->conf_path);
        else if (slash == cfg->conf_path) set_str(cfg->data_dir, sizeof cfg->data_dir, "/");
    }
    mkdir(cfg->data_dir, 0700);

    set_str(cfg->endpoint_id, sizeof cfg->endpoint_id, "bench");
    cfg->server_port = 8737;
    cfg->chat_port = 8738;
    cfg->proxy_mode = PROXY_ENV3130;
    set_str(cfg->driver_mode, sizeof cfg->driver_mode, "oneshot");
    set_str(cfg->driver_class, sizeof cfg->driver_class, "plain");
    set_str(cfg->driver_turn_marker, sizeof cfg->driver_turn_marker, "<<tether-turn-end>>");
    cfg->driver_idle_ms = 1500;
    cfg->driver_session_idle_min = 30;
    join(cfg->journal_path, sizeof cfg->journal_path, cfg->data_dir, "bridge.journal");
    join(cfg->chat_journal_dir, sizeof cfg->chat_journal_dir, cfg->data_dir, "chat-sessions");
    join(cfg->mcp_shim_path, sizeof cfg->mcp_shim_path, cfg->data_dir, "tether-mcp-shim");

    FILE *f = fopen(cfg->conf_path, "r");
    if (!f) {
        snprintf(cfg->parse_error, sizeof cfg->parse_error,
                 "bridge.conf not found at %.*s; the bridge cannot start without its configuration",
                 400, cfg->conf_path);
        return 0;
    }
    char line[2048];
    int lineno = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        char raw[2048];
        snprintf(raw, sizeof raw, "%s", line);
        trim(line);
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) {
            snprintf(cfg->parse_error, sizeof cfg->parse_error,
                     "bridge.conf line %d is not a key=value line; the bridge will not start on a half-read config",
                     lineno);
            fclose(f);
            (void)raw;
            return 0;
        }
        *eq = '\0';
        char *key = line, *val = eq + 1;
        trim(key); trim(val);
        if (strcmp(key, "endpoint_id") == 0) set_str(cfg->endpoint_id, sizeof cfg->endpoint_id, val);
        else if (strcmp(key, "server_host") == 0) set_str(cfg->server_host, sizeof cfg->server_host, val);
        else if (strcmp(key, "server_port") == 0) cfg->server_port = atoi(val);
        else if (strcmp(key, "server_token") == 0) set_str(cfg->server_token, sizeof cfg->server_token, val);
        else if (strcmp(key, "chat_host") == 0) set_str(cfg->chat_host, sizeof cfg->chat_host, val);
        else if (strcmp(key, "chat_port") == 0) cfg->chat_port = atoi(val);
        else if (strcmp(key, "chat_token") == 0) set_str(cfg->chat_token, sizeof cfg->chat_token, val);
        else if (strcmp(key, "proxy") == 0) {
            if (strcmp(val, "off") == 0) cfg->proxy_mode = PROXY_OFF;
            else if (strcmp(val, "env3130") == 0) cfg->proxy_mode = PROXY_ENV3130;
            else { cfg->proxy_mode = PROXY_EXPLICIT; set_str(cfg->proxy_explicit, sizeof cfg->proxy_explicit, val); }
        }
        else if (strcmp(key, "driver_command") == 0) set_str(cfg->driver_command, sizeof cfg->driver_command, val);
        else if (strcmp(key, "driver_args") == 0) set_str(cfg->driver_args, sizeof cfg->driver_args, val);
        else if (strcmp(key, "driver_mode") == 0) set_str(cfg->driver_mode, sizeof cfg->driver_mode, val);
        else if (strcmp(key, "driver_class") == 0) set_str(cfg->driver_class, sizeof cfg->driver_class, val);
        else if (strcmp(key, "driver_turn_marker") == 0) set_str(cfg->driver_turn_marker, sizeof cfg->driver_turn_marker, val);
        else if (strcmp(key, "driver_idle_ms") == 0) cfg->driver_idle_ms = atoi(val);
        else if (strcmp(key, "driver_session_idle_min") == 0) cfg->driver_session_idle_min = atoi(val);
        else if (strcmp(key, "seed_file") == 0) {
            if (cfg->seed_count < BRIDGE_MAX_SEEDS)
                set_str(cfg->seed_files[cfg->seed_count++], BRIDGE_PATH_MAX, val);
        }
        else if (strcmp(key, "journal_path") == 0) set_str(cfg->journal_path, sizeof cfg->journal_path, val);
        else if (strcmp(key, "chat_journal_dir") == 0) set_str(cfg->chat_journal_dir, sizeof cfg->chat_journal_dir, val);
        else if (strcmp(key, "mcp_shim_path") == 0) set_str(cfg->mcp_shim_path, sizeof cfg->mcp_shim_path, val);
        /* Unknown keys are ignored, house style. */
    }
    fclose(f);

    if (strcmp(cfg->driver_mode, "oneshot") != 0 && strcmp(cfg->driver_mode, "session") != 0) {
        snprintf(cfg->parse_error, sizeof cfg->parse_error,
                 "driver_mode must be oneshot or session, not '%s'", cfg->driver_mode);
        return 0;
    }
    if (strcmp(cfg->driver_class, "plain") != 0 && strcmp(cfg->driver_class, "btp") != 0 &&
        strcmp(cfg->driver_class, "mcp") != 0) {
        snprintf(cfg->parse_error, sizeof cfg->parse_error,
                 "driver_class must be plain, btp, or mcp, not '%s'", cfg->driver_class);
        return 0;
    }
    if (cfg->server_port <= 0 || cfg->server_port > 65535 || cfg->chat_port <= 0 || cfg->chat_port > 65535) {
        snprintf(cfg->parse_error, sizeof cfg->parse_error, "server_port and chat_port must be between 1 and 65535");
        return 0;
    }

    /* Per-leg enablement: a missing required key disables that leg
     * with a plain reason; the other leg still runs (section 5.3). */
    cfg->leg_c_enabled = 1;
    if (!cfg->server_host[0]) { cfg->leg_c_enabled = 0; set_str(cfg->leg_c_disabled_reason, sizeof cfg->leg_c_disabled_reason, "server_host is not set in bridge.conf"); }
    else if (!bridge_is_ipv4(cfg->server_host)) { cfg->leg_c_enabled = 0; snprintf(cfg->leg_c_disabled_reason, sizeof cfg->leg_c_disabled_reason, "server_host '%s' is not an IPv4 address; name forms are refused because each address form would need its own proxy approval", cfg->server_host); }
    else if (!cfg->server_token[0]) { cfg->leg_c_enabled = 0; set_str(cfg->leg_c_disabled_reason, sizeof cfg->leg_c_disabled_reason, "server_token is not set in bridge.conf"); }

    cfg->leg_b_enabled = 1;
    if (!cfg->chat_host[0]) { cfg->leg_b_enabled = 0; set_str(cfg->leg_b_disabled_reason, sizeof cfg->leg_b_disabled_reason, "chat_host is not set in bridge.conf"); }
    else if (!bridge_is_ipv4(cfg->chat_host)) { cfg->leg_b_enabled = 0; snprintf(cfg->leg_b_disabled_reason, sizeof cfg->leg_b_disabled_reason, "chat_host '%s' is not an IPv4 address; name forms are refused because each address form would need its own proxy approval", cfg->chat_host); }
    else if (!cfg->chat_token[0]) { cfg->leg_b_enabled = 0; set_str(cfg->leg_b_disabled_reason, sizeof cfg->leg_b_disabled_reason, "chat_token is not set in bridge.conf"); }

    mkdir(cfg->chat_journal_dir, 0700);
    return 1;
}
