#define _POSIX_C_SOURCE 200809L
/* chat_client.c - see chat_client.h. */
#include "chat_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../server/json.h"
#include "proxy.h"

void chat_leg_init(ChatLeg *leg) {
    memset(leg, 0, sizeof *leg);
    leg->fd = -1;
    lr_init(&leg->lr, -1);
}

void chat_leg_close(ChatLeg *leg) {
    if (leg->fd >= 0) close(leg->fd);
    leg->fd = -1;
    leg->up = 0;
    lr_init(&leg->lr, -1);
}

int chat_leg_send(ChatLeg *leg, const char *line) {
    if (leg->fd < 0 || !line) return 0;
    if (!net_send_all(leg->fd, line, strlen(line))) return 0;
    if (!net_send_all(leg->fd, "\n", 1)) return 0;
    return 1;
}

int chat_leg_connect(ChatLeg *leg, const BridgeConfig *cfg, int first_attempt,
                     char *err, size_t err_len) {
    chat_leg_close(leg);
    leg->auth_refused = 0;
    int timeout = first_attempt ? 120000 : 15000;
    char cerr[256];
    int fd = proxy_connect(cfg, cfg->chat_host, cfg->chat_port, timeout, cerr, sizeof cerr);
    if (fd < 0) {
        snprintf(err, err_len, "%s", cerr);
        return 0;
    }
    leg->fd = fd;
    lr_init(&leg->lr, fd);

    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"v\":1,\"type\":\"chat/auth\",\"id\":\"bridge-1\",\"token\":");
    sb_put_json_string(&sb, cfg->chat_token);
    sb_putc(&sb, '}');
    if (!chat_leg_send(leg, sb.buf ? sb.buf : "")) {
        snprintf(err, err_len, "could not send chat/auth");
        sb_free(&sb);
        chat_leg_close(leg);
        return 0;
    }
    sb_free(&sb);
    int why = 0;
    char *resp = lr_read_line(&leg->lr, 30000, &why);
    if (!resp) {
        snprintf(err, err_len, "the rendezvous did not answer chat/auth");
        chat_leg_close(leg);
        return 0;
    }
    char jerr[64];
    Json *j = json_parse(resp, jerr, sizeof jerr);
    free(resp);
    int ok = 0;
    if (j) {
        const Json *o = json_get(j, "ok");
        ok = o && o->type == JSON_BOOL && o->boolean;
        json_free(j);
    }
    if (!ok) {
        chat_leg_close(leg);
        leg->auth_refused = 1;
        snprintf(err, err_len, "auth refused by the rendezvous (chat pairing token mismatch)");
        return 0;
    }
    leg->up = 1;
    leg->last_rx_ms = tp_now_ms();
    leg->last_ping_ms = 0;
    leg->missed_pongs = 0;
    return 1;
}
