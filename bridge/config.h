/* config.h - bridge.conf parsing (docs/CHAT-SPAN.md section 5.3).
 * key=value, house style. Secret values are held only in this
 * struct, in memory and in the protected bridge.conf on disk;
 * accessors elsewhere never log them. */
#ifndef TETHER_BRIDGE_CONFIG_H
#define TETHER_BRIDGE_CONFIG_H

#include <stddef.h>

#define BRIDGE_MAX_SEEDS 8
#define BRIDGE_PATH_MAX 1024

typedef enum { PROXY_ENV3130 = 0, PROXY_OFF = 1, PROXY_EXPLICIT = 2 } ProxyMode;

typedef struct {
    char data_dir[BRIDGE_PATH_MAX];
    char conf_path[BRIDGE_PATH_MAX];
    char endpoint_id[128];
    /* Leg C (MCP) */
    char server_host[64];
    int server_port;
    char server_token[256];
    int leg_c_enabled;
    char leg_c_disabled_reason[256];
    /* Leg B (chat) */
    char chat_host[64];
    int chat_port;
    char chat_token[256];
    int leg_b_enabled;
    char leg_b_disabled_reason[256];
    /* Proxy */
    ProxyMode proxy_mode;
    char proxy_explicit[256]; /* host:port when PROXY_EXPLICIT */
    /* Driver (Leg D) */
    char driver_command[BRIDGE_PATH_MAX];
    char driver_args[1024];
    char driver_mode[16];   /* oneshot | session */
    char driver_class[16];  /* plain | btp | mcp */
    char driver_turn_marker[128];
    int driver_idle_ms;
    int driver_session_idle_min;
    /* Seeds, journals, shim */
    char seed_files[BRIDGE_MAX_SEEDS][BRIDGE_PATH_MAX];
    int seed_count;
    char journal_path[BRIDGE_PATH_MAX];
    char chat_journal_dir[BRIDGE_PATH_MAX];
    char mcp_shim_path[BRIDGE_PATH_MAX];
    char parse_error[512]; /* non-empty: fail closed, do not start */
} BridgeConfig;

/* Load bridge.conf. conf_path may be NULL (then
 * $MUSE_TETHER_BRIDGE_HOME/bridge.conf, else
 * $HOME/.muse-tether-bridge/bridge.conf). Returns 1 when the file
 * parsed (individual legs may still be disabled, with reasons);
 * 0 with cfg->parse_error set when the bridge must not start. */
int bridge_config_load(BridgeConfig *cfg, const char *conf_path);

/* 1 when host is exactly a dotted-quad IPv4 address (the one fixed
 * address form of section 5.2; name forms are refused). */
int bridge_is_ipv4(const char *host);

#endif
