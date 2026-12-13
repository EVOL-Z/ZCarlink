#include "protocol.h"
#include "cebridge_proto.h"
#include "carlife_proto.h"
#include "iccoa_proto.h"

static ICCOA_CONTEXT g_iccoa_ctx;

int ce_proto_session_init(CE_PROTO_SESSION *s, const CE_CONFIG *cfg,
                          CE_FRAME_POOL *pool, const CE_PROTO_CALLBACKS *cb) {
    if (!s || !cfg || !pool) return -1;
    memset(s, 0, sizeof(*s));
    s->cfg          = cfg;
    s->pool         = pool;
    s->active_proto = CE_PROTO_UNKNOWN;
    if (cb) s->cb   = *cb;

    InitializeCriticalSection(&s->tx_lock);
    InitializeCriticalSection(&s->session_lock);
    iccoa_init(&g_iccoa_ctx, cfg->iccoa_mode, NULL);
    return 0;
}

void ce_proto_session_destroy(CE_PROTO_SESSION *s) {
    if (!s) return;
    DeleteCriticalSection(&s->tx_lock);
    DeleteCriticalSection(&s->session_lock);
}

int ce_proto_run_session(CE_PROTO_SESSION *s, CE_TRANSPORT *t) {
    uint8_t first4[4];
    int r;
    uint32_t magic;

    if (!s || !t) return -1;

    /* 串行化多通道会话准入，防止蓝牙/USB 握手打断正在进行的 Wi-Fi 投屏 */
    EnterCriticalSection(&s->session_lock);
    EnterCriticalSection(&s->tx_lock);
    s->transport = t;
    LeaveCriticalSection(&s->tx_lock);

    s->running         = 1;
    s->frames_received = 0;
    s->bytes_received  = 0;

    r = ce_transport_recv_exact(t, first4, 4, 5000);
    if (r > 0) {
        magic = ce_read_u32_le(first4);
        if (magic == CEB_MAGIC && s->cfg->enable_cebridge) {
            cebridge_handle_session(s, first4);
        } else if (first4[0] == ICCOA_MAGIC_0 && first4[1] == ICCOA_MAGIC_1 && s->cfg->enable_iccoa) {
            iccoa_handle_session(s, &g_iccoa_ctx, first4);
        }
    }

    EnterCriticalSection(&s->tx_lock);
    s->active_proto = CE_PROTO_UNKNOWN;
    s->transport    = NULL;
    LeaveCriticalSection(&s->tx_lock);

    s->running = 0;
    if (s->cb.on_status_change) {
        s->cb.on_status_change(s->cb.user_data, CE_PROTO_UNKNOWN, "Waiting for phone...", 0);
    }
    LeaveCriticalSection(&s->session_lock);
    return (r > 0) ? 0 : -1;
}

int ce_proto_send_touch(CE_PROTO_SESSION *s, CE_TOUCH_ACTION action, uint16_t x, uint16_t y) {
    if (!s) return -1;
    if (s->active_proto == CE_PROTO_CEBRIDGE) {
        return cebridge_send_touch(s, action, x, y);
    } else if (s->active_proto == CE_PROTO_ICCOA) {
        return iccoa_send_uibc_touch(s, &g_iccoa_ctx, action, x, y);
    } else {
#ifndef ZCARLINK_NO_WIFI
        return carlife_send_touch(action, x, y);
#else
        return -1;
#endif
    }
}

int ce_proto_send_key(CE_PROTO_SESSION *s, CE_KEY_CODE key) {
    if (!s) return -1;
    if (s->active_proto == CE_PROTO_CEBRIDGE) {
        return cebridge_send_key(s, key);
    } else {
#ifndef ZCARLINK_NO_WIFI
        return carlife_send_key(key);
#else
        return -1;
#endif
    }
}

void ce_proto_stop(CE_PROTO_SESSION *s) {
    if (s) s->running = 0;
}

int ce_transport_recv_exact(CE_TRANSPORT *t, uint8_t *buf, uint32_t len, uint32_t timeout_ms) {
    uint32_t got = 0;
    uint32_t start = GetTickCount();
    int n;

    while (got < len) {
        uint32_t elapsed = GetTickCount() - start;
        uint32_t rem = (elapsed < timeout_ms) ? (timeout_ms - elapsed) : 10;
        n = t->ops->recv_bytes(t, buf + got, len - got, rem);
        if (n < 0) return -1;
        if (n == 0) {
            if (GetTickCount() - start >= timeout_ms) {
                return (got == 0) ? 0 : -1;
            }
            continue;
        }
        got += (uint32_t)n;
    }
    return (int)got;
}
