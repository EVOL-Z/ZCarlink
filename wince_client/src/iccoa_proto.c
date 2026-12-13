#include "iccoa_proto.h"

/*
 * ICCOA CarLink 协议状态机与帧解析实现:
 *   帧格式 (8 字节头):
 *     [0]    'I' (0x49)
 *     [1]    'C' (0x43)
 *     [2]    version (0x02)
 *     [3]    service_id (ICCOA_SVC_*)
 *     [4..5] seq_no (uint16 BE)
 *     [6..7] payload_len (uint16 BE)
 */

void iccoa_init(ICCOA_CONTEXT *ctx, int mode, const ICCOA_HAL_OPS *hal) {
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->mode  = mode;
    ctx->hal   = hal;
    ctx->state = (mode == 1) ? ICCOA_STATE_DONGLE_PASSTHROUGH : ICCOA_STATE_IDLE;
}

const char *iccoa_state_str(ICCOA_STATE st) {
    switch (st) {
    case ICCOA_STATE_IDLE:               return "ICCOA Idle";
    case ICCOA_STATE_BLE_ADVERTISING:    return "ICCOA BLE Adv";
    case ICCOA_STATE_AUTH_CHALLENGE:     return "ICCOA Auth";
    case ICCOA_STATE_WIFI_P2P_NEGO:      return "ICCOA WiFi P2P";
    case ICCOA_STATE_STREAMING:          return "ICCOA Streaming";
    case ICCOA_STATE_DONGLE_PASSTHROUGH: return "ICCOA Dongle Mode";
    default:                             return "ICCOA Error";
    }
}

static int iccoa_send_frame(CE_TRANSPORT *t, ICCOA_CONTEXT *ctx, uint8_t svc_id,
                            const uint8_t *payload, uint16_t len) {
    uint8_t hdr[8];
    hdr[0] = ICCOA_MAGIC_0;
    hdr[1] = ICCOA_MAGIC_1;
    hdr[2] = ICCOA_PROTO_VER;
    hdr[3] = svc_id;
    ce_write_u16_be(hdr + 4, ++ctx->seq_no);
    ce_write_u16_be(hdr + 6, len);

    if (t->ops->send_bytes(t, hdr, 8) < 0) return -1;
    if (len > 0 && payload) {
        if (t->ops->send_bytes(t, payload, len) < 0) return -1;
    }
    return 0;
}

int iccoa_handle_session(CE_PROTO_SESSION *s, ICCOA_CONTEXT *ctx, const uint8_t *first4) {
    uint8_t hdr[8];
    int first_pkt = 1;

    s->active_proto = CE_PROTO_ICCOA;
    ctx->state = (ctx->mode == 1) ? ICCOA_STATE_DONGLE_PASSTHROUGH : ICCOA_STATE_AUTH_CHALLENGE;

    if (s->cb.on_status_change) {
        s->cb.on_status_change(s->cb.user_data, CE_PROTO_ICCOA,
                               iccoa_state_str(ctx->state), 1);
    }

    while (s->running) {
        uint8_t svc_id;
        uint16_t plen;
        int r;

        if (first_pkt && first4) {
            memcpy(hdr, first4, 4);
            r = ce_transport_recv_exact(s->transport, hdr + 4, 4, 3000);
            first_pkt = 0;
        } else {
            r = ce_transport_recv_exact(s->transport, hdr, 8, 3000);
        }

        if (r < 0) break;
        if (r == 0) continue;

        if (hdr[0] != ICCOA_MAGIC_0 || hdr[1] != ICCOA_MAGIC_1) {
            break;
        }

        svc_id = hdr[3];
        plen   = ce_read_u16_be(hdr + 6);
        if (plen > s->pool->video_rx_cap) break;

        if (plen > 0) {
            r = ce_transport_recv_exact(s->transport, s->pool->video_rx_buf, plen, 5000);
            if (r <= 0) break;
        }

        switch (svc_id) {
        case ICCOA_SVC_AUTH:
            if (ctx->hal && ctx->hal->auth_sign_challenge) {
                uint8_t sig[256];
                uint16_t sig_len = sizeof(sig);
                if (ctx->hal->auth_sign_challenge(s->pool->video_rx_buf, plen, sig, &sig_len) == 0) {
                    iccoa_send_frame(s->transport, ctx, ICCOA_SVC_AUTH, sig, sig_len);
                    ctx->state = ICCOA_STATE_WIFI_P2P_NEGO;
                }
            } else {
                /* 未接入官方 OEM 证书时返回透传/测试应答，便于联调外部盒子 */
                uint8_t ack[4] = { 0x00, 0x01, 0x00, 0x00 };
                iccoa_send_frame(s->transport, ctx, ICCOA_SVC_AUTH, ack, 4);
                ctx->state = ICCOA_STATE_STREAMING;
            }
            break;

        case ICCOA_SVC_VIDEO:
            ctx->state = ICCOA_STATE_STREAMING;
            if (plen > 0 && s->cb.on_video_encoded) {
                s->cb.on_video_encoded(s->cb.user_data, 2 /* H264 */,
                                       s->pool->video_rx_buf, plen);
                s->frames_received++;
            }
            break;

        case ICCOA_SVC_AUDIO:
            if (plen > 0 && s->cb.on_audio_pcm && s->cfg->enable_audio) {
                s->cb.on_audio_pcm(s->cb.user_data, s->pool->video_rx_buf, plen,
                                   s->cfg->sample_rate, s->cfg->channels);
            }
            break;

        case ICCOA_SVC_HEARTBEAT:
            iccoa_send_frame(s->transport, ctx, ICCOA_SVC_HEARTBEAT, NULL, 0);
            break;

        default:
            break;
        }
    }

    ctx->state = ICCOA_STATE_IDLE;
    return 0;
}

int iccoa_send_uibc_touch(CE_PROTO_SESSION *s, ICCOA_CONTEXT *ctx,
                          CE_TOUCH_ACTION action, uint16_t x, uint16_t y) {
    uint8_t uibc[6];
    if (!s || !s->transport || s->transport->state != CE_LINK_CONNECTED) return -1;
    uibc[0] = (uint8_t)action;
    uibc[1] = 1; /* pointer count */
    ce_write_u16_be(uibc + 2, x);
    ce_write_u16_be(uibc + 4, y);
    return iccoa_send_frame(s->transport, ctx, ICCOA_SVC_UIBC, uibc, sizeof(uibc));
}
