#include "transport.h"
#include "ce_ws2_dyn.h"

/*
 * Wi-Fi / USB-RNDIS TCP 传输层 (全动态 WS2 加载版)
 */

typedef struct _WIFI_PRIV {
    SOCKET listen_sock;
    SOCKET client_sock;
    uint16_t port;
} WIFI_PRIV;

static WIFI_PRIV g_wifi_priv;

static int set_socket_nodelay_and_buf(SOCKET s) {
    int flag = 1;
    int rcvbuf = 131072;
    int sndbuf = 32768;
    if (g_ws2.psetsockopt) {
        g_ws2.psetsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&flag, sizeof(flag));
        g_ws2.psetsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvbuf, sizeof(rcvbuf));
        g_ws2.psetsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&sndbuf, sizeof(sndbuf));
    }
    return 0;
}

static int wifi_open(CE_TRANSPORT *t, const CE_CONFIG *cfg) {
    WIFI_PRIV *p = (WIFI_PRIV *)t->priv;
    struct sockaddr_in addr;
    int reuse = 1;

    if (!ce_ws2_is_ready()) {
        t->state = CE_LINK_IDLE;
        strcpy(t->peer_info, "No WS2 (USB Only)");
        return -1;
    }

    p->listen_sock = g_ws2.psocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (p->listen_sock == INVALID_SOCKET) {
        t->state = CE_LINK_ERROR;
        return -1;
    }

    if (g_ws2.psetsockopt) {
        g_ws2.psetsockopt(p->listen_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = ce_htonl(INADDR_ANY);
    addr.sin_port        = ce_htons(cfg->wifi_port);
    p->port              = cfg->wifi_port;

    if (g_ws2.pbind(p->listen_sock, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        g_ws2.pclosesocket(p->listen_sock);
        p->listen_sock = INVALID_SOCKET;
        t->state = CE_LINK_ERROR;
        return -1;
    }

    if (g_ws2.plisten(p->listen_sock, 2) == SOCKET_ERROR) {
        g_ws2.pclosesocket(p->listen_sock);
        p->listen_sock = INVALID_SOCKET;
        t->state = CE_LINK_ERROR;
        return -1;
    }

    p->client_sock = INVALID_SOCKET;
    t->state = CE_LINK_LISTENING;
    sprintf(t->peer_info, "TCP:%u", (unsigned int)cfg->wifi_port);
    return 0;
}

static void wifi_disconnect_client(CE_TRANSPORT *t) {
    WIFI_PRIV *p = (WIFI_PRIV *)t->priv;
    if (p->client_sock != INVALID_SOCKET && g_ws2.pclosesocket) {
        g_ws2.pclosesocket(p->client_sock);
        p->client_sock = INVALID_SOCKET;
    }
    if (p->listen_sock != INVALID_SOCKET) {
        t->state = CE_LINK_LISTENING;
    }
}

static void wifi_close(CE_TRANSPORT *t) {
    WIFI_PRIV *p = (WIFI_PRIV *)t->priv;
    wifi_disconnect_client(t);
    if (p->listen_sock != INVALID_SOCKET && g_ws2.pclosesocket) {
        g_ws2.pclosesocket(p->listen_sock);
        p->listen_sock = INVALID_SOCKET;
    }
    t->state = CE_LINK_IDLE;
}

static int wifi_accept(CE_TRANSPORT *t, uint32_t timeout_ms) {
    WIFI_PRIV *p = (WIFI_PRIV *)t->priv;
    fd_set rfds;
    struct timeval tv;
    struct sockaddr_in peer;
    int peer_len = sizeof(peer);
    char ip_str[32];
    int r;

    if (!ce_ws2_is_ready() || p->listen_sock == INVALID_SOCKET) return -1;

    FD_ZERO(&rfds);
    FD_SET(p->listen_sock, &rfds);
    tv.tv_sec  = (long)(timeout_ms / 1000);
    tv.tv_usec = (long)((timeout_ms % 1000) * 1000);

    r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
    if (r <= 0) return 0;

    p->client_sock = g_ws2.paccept(p->listen_sock, (struct sockaddr *)&peer, &peer_len);
    if (p->client_sock == INVALID_SOCKET) {
        return -1;
    }

    set_socket_nodelay_and_buf(p->client_sock);
    t->state = CE_LINK_CONNECTED;
    ce_ipv4_to_str(peer.sin_addr.s_addr, ip_str, sizeof(ip_str));
    sprintf(t->peer_info, "TCP %s", ip_str);
    return 1;
}

static int wifi_send(CE_TRANSPORT *t, const uint8_t *buf, uint32_t len) {
    WIFI_PRIV *p = (WIFI_PRIV *)t->priv;
    uint32_t sent = 0;
    int n;

    if (!ce_ws2_is_ready() || p->client_sock == INVALID_SOCKET) return -1;
    while (sent < len) {
        n = g_ws2.psend(p->client_sock, (const char *)(buf + sent), (int)(len - sent), 0);
        if (n <= 0) return -1;
        sent += (uint32_t)n;
    }
    return (int)sent;
}

static int wifi_recv(CE_TRANSPORT *t, uint8_t *buf, uint32_t max_len, uint32_t timeout_ms) {
    WIFI_PRIV *p = (WIFI_PRIV *)t->priv;
    fd_set rfds;
    struct timeval tv;
    int r, n;

    if (!ce_ws2_is_ready() || p->client_sock == INVALID_SOCKET) return -1;

    FD_ZERO(&rfds);
    FD_SET(p->client_sock, &rfds);
    tv.tv_sec  = (long)(timeout_ms / 1000);
    tv.tv_usec = (long)((timeout_ms % 1000) * 1000);

    r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
    if (r == 0) return 0;
    if (r < 0)  return -1;

    n = g_ws2.precv(p->client_sock, (char *)buf, (int)max_len, 0);
    if (n <= 0) return -1;
    return n;
}

static const CE_TRANSPORT_OPS g_wifi_ops = {
    wifi_open,
    wifi_close,
    wifi_accept,
    wifi_send,
    wifi_recv,
    wifi_disconnect_client
};

int ce_transport_wifi_init(CE_TRANSPORT *t) {
    if (!t) return -1;
    memset(t, 0, sizeof(*t));
    memset(&g_wifi_priv, 0, sizeof(g_wifi_priv));
    g_wifi_priv.listen_sock = INVALID_SOCKET;
    g_wifi_priv.client_sock = INVALID_SOCKET;
    t->type  = CE_LINK_WIFI;
    t->state = CE_LINK_IDLE;
    t->ops   = &g_wifi_ops;
    t->priv  = &g_wifi_priv;
    return 0;
}

typedef struct _BEACON_CTX {
    CE_CONFIG     cfg;
    volatile int *stop_flag;
} BEACON_CTX;

static BEACON_CTX g_beacon_ctx;

static DWORD WINAPI wifi_beacon_thread(LPVOID param) {
    BEACON_CTX *ctx = (BEACON_CTX *)param;
    SOCKET s;
    int opt = 1;
    struct sockaddr_in bind_addr;
    struct sockaddr_in bcast_dst;
    char payload[256];
    int payload_len;
    uint32_t last_bcast = 0;

    if (!ce_ws2_is_ready() || !g_ws2.psendto || !g_ws2.precvfrom) return 0;

    s = g_ws2.psocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;

    if (g_ws2.psetsockopt) {
        g_ws2.psetsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
        g_ws2.psetsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&opt, sizeof(opt));
    }

    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family      = AF_INET;
    bind_addr.sin_addr.s_addr = ce_htonl(INADDR_ANY);
    bind_addr.sin_port        = ce_htons(ctx->cfg.discovery_port);
    g_ws2.pbind(s, (struct sockaddr *)&bind_addr, sizeof(bind_addr));

    memset(&bcast_dst, 0, sizeof(bcast_dst));
    bcast_dst.sin_family      = AF_INET;
    bcast_dst.sin_addr.s_addr = ce_htonl(INADDR_BROADCAST);
    bcast_dst.sin_port        = ce_htons(ctx->cfg.discovery_port);

    sprintf(payload,
            "ZCARLINK|v1|%s|%u|%d|%d|carlife=%u",
            ctx->cfg.device_name,
            (unsigned int)ctx->cfg.wifi_port,
            ctx->cfg.width,
            ctx->cfg.height,
            (unsigned int)ctx->cfg.carlife_ctrl_port);
    payload_len = (int)strlen(payload);

    while (!(*ctx->stop_flag)) {
        fd_set rfds;
        struct timeval tv;
        uint32_t now = GetTickCount();
        int r;

        if (now - last_bcast >= 1500) {
            g_ws2.psendto(s, payload, payload_len, 0, (struct sockaddr *)&bcast_dst, sizeof(bcast_dst));
            last_bcast = now;
        }

        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        tv.tv_sec  = 0;
        tv.tv_usec = 300000;
        r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
        if (r > 0) {
            char rx[64];
            struct sockaddr_in from;
            int from_len = sizeof(from);
            int n = g_ws2.precvfrom(s, rx, sizeof(rx) - 1, 0, (struct sockaddr *)&from, &from_len);
            if (n > 0) {
                rx[n] = '\0';
                if (strncmp(rx, "ZCARLINK_PROBE", 14) == 0) {
                    g_ws2.psendto(s, payload, payload_len, 0, (struct sockaddr *)&from, from_len);
                }
            }
        }
    }

    g_ws2.pclosesocket(s);
    return 0;
}

int ce_wifi_start_discovery_beacon(const CE_CONFIG *cfg, volatile int *stop_flag) {
    HANDLE h;
    if (!cfg || !stop_flag || !ce_ws2_is_ready()) return -1;
    g_beacon_ctx.cfg       = *cfg;
    g_beacon_ctx.stop_flag = stop_flag;
    h = CreateThread(NULL, 32768, wifi_beacon_thread, &g_beacon_ctx, 0, NULL);
    if (!h) return -1;
    CloseHandle(h);
    return 0;
}
