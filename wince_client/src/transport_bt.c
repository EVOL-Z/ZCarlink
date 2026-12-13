#include "transport.h"
#include "ce_ws2_dyn.h"

/*
 * WinCE 6.0 经典蓝牙 RFCOMM/SPP 传输层 (全动态 WS2 加载版)
 */

typedef struct _BT_PRIV {
    SOCKET  listen_sock;
    SOCKET  client_sock;
    uint8_t channel;
} BT_PRIV;

static BT_PRIV g_bt_priv;

static int bt_open(CE_TRANSPORT *t, const CE_CONFIG *cfg) {
    BT_PRIV *p = (BT_PRIV *)t->priv;
    CE_SOCKADDR_BTH sa;

    if (!ce_ws2_is_ready()) {
        t->state = CE_LINK_IDLE;
        return -1;
    }

    p->listen_sock = g_ws2.psocket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (p->listen_sock == INVALID_SOCKET) {
        t->state = CE_LINK_IDLE;
        return -1;
    }

    memset(&sa, 0, sizeof(sa));
    sa.addressFamily = AF_BTH;
    sa.port          = cfg->bt_rfcomm_channel;
    p->channel       = cfg->bt_rfcomm_channel;

    if (g_ws2.pbind(p->listen_sock, (struct sockaddr *)&sa, sizeof(sa)) == SOCKET_ERROR) {
        sa.port = 0;
        if (g_ws2.pbind(p->listen_sock, (struct sockaddr *)&sa, sizeof(sa)) == SOCKET_ERROR) {
            g_ws2.pclosesocket(p->listen_sock);
            p->listen_sock = INVALID_SOCKET;
            t->state = CE_LINK_ERROR;
            return -1;
        }
    }

    if (g_ws2.plisten(p->listen_sock, 1) == SOCKET_ERROR) {
        g_ws2.pclosesocket(p->listen_sock);
        p->listen_sock = INVALID_SOCKET;
        t->state = CE_LINK_ERROR;
        return -1;
    }

    p->client_sock = INVALID_SOCKET;
    t->state = CE_LINK_LISTENING;
    sprintf(t->peer_info, "BT RFCOMM CH:%u", (unsigned int)p->channel);
    return 0;
}

static void bt_disconnect_client(CE_TRANSPORT *t) {
    BT_PRIV *p = (BT_PRIV *)t->priv;
    if (p->client_sock != INVALID_SOCKET && g_ws2.pclosesocket) {
        g_ws2.pclosesocket(p->client_sock);
        p->client_sock = INVALID_SOCKET;
    }
    if (p->listen_sock != INVALID_SOCKET) {
        t->state = CE_LINK_LISTENING;
    }
}

static void bt_close(CE_TRANSPORT *t) {
    BT_PRIV *p = (BT_PRIV *)t->priv;
    bt_disconnect_client(t);
    if (p->listen_sock != INVALID_SOCKET && g_ws2.pclosesocket) {
        g_ws2.pclosesocket(p->listen_sock);
        p->listen_sock = INVALID_SOCKET;
    }
    t->state = CE_LINK_IDLE;
}

static int bt_accept(CE_TRANSPORT *t, uint32_t timeout_ms) {
    BT_PRIV *p = (BT_PRIV *)t->priv;
    fd_set rfds;
    struct timeval tv;
    int r;

    if (!ce_ws2_is_ready() || p->listen_sock == INVALID_SOCKET) return -1;

    FD_ZERO(&rfds);
    FD_SET(p->listen_sock, &rfds);
    tv.tv_sec  = (long)(timeout_ms / 1000);
    tv.tv_usec = (long)((timeout_ms % 1000) * 1000);

    r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
    if (r <= 0) return 0;

    p->client_sock = g_ws2.paccept(p->listen_sock, NULL, NULL);
    if (p->client_sock == INVALID_SOCKET) return -1;

    t->state = CE_LINK_CONNECTED;
    strcpy(t->peer_info, "BT SPP Connected");
    return 1;
}

static int bt_send(CE_TRANSPORT *t, const uint8_t *buf, uint32_t len) {
    BT_PRIV *p = (BT_PRIV *)t->priv;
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

static int bt_recv(CE_TRANSPORT *t, uint8_t *buf, uint32_t max_len, uint32_t timeout_ms) {
    BT_PRIV *p = (BT_PRIV *)t->priv;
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

static const CE_TRANSPORT_OPS g_bt_ops = {
    bt_open,
    bt_close,
    bt_accept,
    bt_send,
    bt_recv,
    bt_disconnect_client
};

int ce_transport_bt_init(CE_TRANSPORT *t) {
    if (!t) return -1;
    memset(t, 0, sizeof(*t));
    memset(&g_bt_priv, 0, sizeof(g_bt_priv));
    g_bt_priv.listen_sock = INVALID_SOCKET;
    g_bt_priv.client_sock = INVALID_SOCKET;
    t->type  = CE_LINK_BT;
    t->state = CE_LINK_IDLE;
    t->ops   = &g_bt_ops;
    t->priv  = &g_bt_priv;
    return 0;
}
