#include "cebridge_proto.h"

/*
 * CEBridge 协议实现 (高稳定性加固版):
 *   - tx_lock 串行化 + 单包合并发送，彻底消除触控事件与心跳/ACK 并发交错导致帧同步丢失
 *   - 心跳区分 REQ (flags=0) 与 ACK (flags=CEB_FLAG_HB_ACK)，彻底杜绝无限乒乓风暴
 *   - 针对 <128MB WinCE 6 设备零堆分配、零多余拷贝
 */

static int ceb_send_packet(CE_PROTO_SESSION *s, uint16_t msg_type, uint16_t flags,
                           const uint8_t *payload, uint32_t len) {
    uint8_t stack_buf[256];
    int ret = -1;
    CE_TRANSPORT *t;

    if (!s) return -1;
    EnterCriticalSection(&s->tx_lock);
    t = s->transport;
    if (t && t->ops && t->state == CE_LINK_CONNECTED) {
        if (len + CEB_HDR_SIZE <= sizeof(stack_buf)) {
            /* 控制/触控/心跳小包合并为单次 send()，零拆分零交错 */
            ce_write_u32_le(stack_buf + 0, CEB_MAGIC);
            ce_write_u16_le(stack_buf + 4, msg_type);
            ce_write_u16_le(stack_buf + 6, flags);
            ce_write_u32_le(stack_buf + 8, len);
            if (len > 0 && payload) {
                memcpy(stack_buf + CEB_HDR_SIZE, payload, len);
            }
            ret = (t->ops->send_bytes(t, stack_buf, CEB_HDR_SIZE + len) >= 0) ? 0 : -1;
        } else {
            uint8_t hdr[CEB_HDR_SIZE];
            ce_write_u32_le(hdr + 0, CEB_MAGIC);
            ce_write_u16_le(hdr + 4, msg_type);
            ce_write_u16_le(hdr + 6, flags);
            ce_write_u32_le(hdr + 8, len);
            if (t->ops->send_bytes(t, hdr, CEB_HDR_SIZE) >= 0) {
                if (len == 0 || !payload || t->ops->send_bytes(t, payload, len) >= 0) {
                    ret = 0;
                }
            }
        }
    }
    LeaveCriticalSection(&s->tx_lock);
    return ret;
}

static int ceb_send_hello_ack(CE_PROTO_SESSION *s) {
    uint8_t body[20];
    CE_MEM_INFO mi;
    int dock_w = ce_calc_stream_dock_w(s->cfg->width);
    uint32_t caps = 0x01 | 0x02 | 0x08 | 0x20 | 0x40; /* bit5=MJPEG, bit6=闭环性能遥测ACK */
    uint16_t video_w = (s->cfg->width > dock_w) ? (uint16_t)(s->cfg->width - dock_w) : (uint16_t)s->cfg->width;
    uint16_t avail_mb;
    if (s->cfg->enable_audio) caps |= 0x04;
    if (s->transport && s->transport->type == CE_LINK_USB) caps |= 0x10; /* 支持 USB ADB Shell 通道 */
    if (s->cfg->enable_hw_decode && s->hw_h264_ready) caps |= 0x80;      /* bit7=通用 H.264 硬件解码就绪 */

    ce_get_mem_info(&mi);
    avail_mb = (uint16_t)((mi.avail_phys_kb + 512U) / 1024U);

    ce_write_u16_le(body + 0, 2); /* proto_ver = 2 (含屏幕与内存自适应遥测) */
    ce_write_u16_le(body + 2, video_w);
    ce_write_u16_le(body + 4, (uint16_t)s->cfg->height);
    ce_write_u16_le(body + 6, (uint16_t)s->cfg->max_fps);
    ce_write_u32_le(body + 8, caps);
    ce_write_u32_le(body + 12, s->pool->video_rx_cap);
    ce_write_u16_le(body + 16, (uint16_t)s->cfg->width);
    ce_write_u16_le(body + 18, avail_mb);

    return ceb_send_packet(s, CEB_MSG_HELLO_ACK, 0, body, sizeof(body));
}

static void ceb_record_frame_perf(CE_PROTO_SESSION *s, uint32_t dec_ms) {
    uint32_t now = GetTickCount();
    uint32_t sample_q4 = ((dec_ms > 500U) ? 500U : dec_ms) << 4;
    if (s->avg_decode_ms_q4 == 0) {
        s->avg_decode_ms_q4 = sample_q4;
    } else {
        s->avg_decode_ms_q4 = (s->avg_decode_ms_q4 * 3U + sample_q4) >> 2;
    }
    s->fps_window_frames++;
    if (s->fps_window_tick == 0) {
        s->fps_window_tick = now;
    } else {
        uint32_t dt = now - s->fps_window_tick;
        if (dt >= 1000U) {
            uint32_t fps10 = (s->fps_window_frames * 10000U) / dt;
            if (fps10 > 600U) fps10 = 600U;
            s->actual_fps_x10 = (uint16_t)fps10;
            s->fps_window_frames = 0;
            s->fps_window_tick = now;
        }
    }
}

static int ceb_dispatch_packet(CE_PROTO_SESSION *s, uint16_t msg_type, uint16_t flags,
                               const uint8_t *payload, uint32_t len) {
    s->last_rx_tick = GetTickCount();
    s->bytes_received += len + CEB_HDR_SIZE;

    switch (msg_type) {
    case CEB_MSG_HELLO:
        ceb_send_hello_ack(s);
        if (s->cb.on_status_change) {
            s->cb.on_status_change(s->cb.user_data, CE_PROTO_CEBRIDGE,
                                   "ZCarlink Connected (Android 10-17)", 1);
        }
        break;

    case CEB_MSG_VIDEO_TILE_RLE:
        if (len >= 8 && s->cb.on_video_tile_rle) {
            uint32_t t0 = GetTickCount();
            uint16_t x = ce_read_u16_le(payload + 0);
            uint16_t y = ce_read_u16_le(payload + 2);
            uint16_t w = ce_read_u16_le(payload + 4);
            uint16_t h = ce_read_u16_le(payload + 6);
            s->cb.on_video_tile_rle(s->cb.user_data, x, y, w, h, payload + 8, len - 8);
            if ((flags & CEB_FLAG_COMMIT_FRAME) && s->cb.on_frame_commit) {
                s->frames_received++;
                s->cb.on_frame_commit(s->cb.user_data);
                ceb_record_frame_perf(s, GetTickCount() - t0);
            }
        }
        break;

    case CEB_MSG_VIDEO_RAW565:
        if (len >= 4 && s->cb.on_video_raw_rgb565) {
            uint32_t t0 = GetTickCount();
            uint16_t w = ce_read_u16_le(payload + 0);
            uint16_t h = ce_read_u16_le(payload + 2);
            s->cb.on_video_raw_rgb565(s->cb.user_data, w, h, payload + 4, len - 4);
            s->frames_received++;
            if (s->cb.on_frame_commit) {
                s->cb.on_frame_commit(s->cb.user_data);
            }
            ceb_record_frame_perf(s, GetTickCount() - t0);
        }
        break;

    case CEB_MSG_VIDEO_MJPEG:
    case CEB_MSG_VIDEO_H264:
        if (len > 0 && s->cb.on_video_encoded) {
            uint32_t t0 = GetTickCount();
            uint8_t codec = (msg_type == CEB_MSG_VIDEO_MJPEG) ? 1 : 2;
            s->cb.on_video_encoded(s->cb.user_data, codec, payload, len);
            s->frames_received++;
            ceb_record_frame_perf(s, GetTickCount() - t0);
        }
        break;

    case CEB_MSG_AUDIO_PCM:
        if (len >= 8 && s->cb.on_audio_pcm && s->cfg->enable_audio) {
            uint32_t rate = ce_read_u32_le(payload + 0);
            uint16_t ch   = ce_read_u16_le(payload + 4);
            s->cb.on_audio_pcm(s->cb.user_data, payload + 8, len - 8, rate, ch);
        }
        break;

    case CEB_MSG_ADB_SHELL:
        if (len > 0 && len < 520 && payload) {
            char cmd[524];
            memcpy(cmd, payload, len);
            cmd[len] = '\0';
            ce_usb_exec_adb_shell(cmd);
        }
        break;

    case CEB_MSG_HEARTBEAT:
        /* 仅对心跳请求 (flags 无 CEB_FLAG_HB_ACK) 回复带 8 字节实时遥测的 ACK，并解析手机端电量/信号遥测 */
        if ((flags & CEB_FLAG_HB_ACK) == 0) {
            uint8_t telem[8];
            CE_MEM_INFO mi;
            uint16_t avg_ms = (uint16_t)(s->avg_decode_ms_q4 >> 4);
            uint16_t avail_mb;
            if (len >= 4 && payload && s->cb.on_phone_status) {
                int batt  = (payload[0] <= 100) ? (int)payload[0] : -1;
                int chg   = (payload[1] != 0) ? 1 : 0;
                int bars  = (int)payload[2];
                int ntyp  = (int)payload[3];
                int bars2 = (len >= 5 && payload[4] <= 4) ? (int)payload[4] : -1;
                if (bars > 4) bars = 4;
                s->cb.on_phone_status(s->cb.user_data, batt, chg, bars, ntyp, bars2);
            }
            ce_get_mem_info(&mi);
            avail_mb = (uint16_t)((mi.avail_phys_kb + 512U) / 1024U);
            ce_write_u16_le(telem + 0, avg_ms);
            ce_write_u16_le(telem + 2, s->actual_fps_x10);
            ce_write_u16_le(telem + 4, avail_mb);
            ce_write_u16_le(telem + 6, (uint16_t)s->cfg->max_fps);
            ceb_send_packet(s, CEB_MSG_HEARTBEAT, CEB_FLAG_HB_ACK, telem, sizeof(telem));
        }
        break;

    case CEB_MSG_WIFI_HANDOFF:
        {
            char info[96];
            sprintf(info, "WIFI_PORT=%u;W=%d;H=%d",
                    (unsigned int)s->cfg->wifi_port, s->cfg->width, s->cfg->height);
            ceb_send_packet(s, CEB_MSG_WIFI_HANDOFF, 0,
                            (const uint8_t *)info, (uint32_t)strlen(info));
        }
        break;

    default:
        break;
    }
    return 0;
}

int cebridge_handle_session(CE_PROTO_SESSION *s, const uint8_t *first4) {
    uint8_t hdr[CEB_HDR_SIZE];
    int first_pkt = 1;

    s->active_proto = CE_PROTO_CEBRIDGE;
    s->last_rx_tick = GetTickCount();

    while (s->running) {
        uint32_t magic, payload_len;
        uint16_t msg_type, flags;
        int r;

        if (first_pkt && first4) {
            memcpy(hdr, first4, 4);
            r = ce_transport_recv_exact(s->transport, hdr + 4, CEB_HDR_SIZE - 4, 3000);
            first_pkt = 0;
            if (r <= 0) break; /* 已经读了前 4 字节，后续 8 字节缺失说明半包断流 */
        } else {
            r = ce_transport_recv_exact(s->transport, hdr, CEB_HDR_SIZE, 3000);
            if (r < 0) break;
            if (r == 0) {
                /* 仅在 0 字节到达（纯空闲超时）时检查 20 秒保活阈值 */
                if (GetTickCount() - s->last_rx_tick > 20000) {
                    break;
                }
                continue;
            }
        }

        magic       = ce_read_u32_le(hdr + 0);
        msg_type    = ce_read_u16_le(hdr + 4);
        flags       = ce_read_u16_le(hdr + 6);
        payload_len = ce_read_u32_le(hdr + 8);

        if (magic != CEB_MAGIC) {
            break;
        }

        if (payload_len > s->pool->video_rx_cap) {
            break;
        }

        if (payload_len > 0) {
            r = ce_transport_recv_exact(s->transport, s->pool->video_rx_buf, payload_len, 10000);
            if (r <= 0) break;
        }

        ceb_dispatch_packet(s, msg_type, flags, s->pool->video_rx_buf, payload_len);
    }

    return 0;
}

int cebridge_send_touch(CE_PROTO_SESSION *s, CE_TOUCH_ACTION action, uint16_t x, uint16_t y) {
    uint8_t body[8];
    if (!s || !s->transport || s->transport->state != CE_LINK_CONNECTED) return -1;
    ce_write_u16_le(body + 0, (uint16_t)action);
    ce_write_u16_le(body + 2, x);
    ce_write_u16_le(body + 4, y);
    ce_write_u16_le(body + 6, 0);
    return ceb_send_packet(s, CEB_MSG_TOUCH, 0, body, sizeof(body));
}

int cebridge_send_key(CE_PROTO_SESSION *s, CE_KEY_CODE key) {
    uint8_t body[4];
    if (!s || !s->transport || s->transport->state != CE_LINK_CONNECTED) return -1;
    ce_write_u32_le(body, (uint32_t)key);
    return ceb_send_packet(s, CEB_MSG_KEY, 0, body, sizeof(body));
}
