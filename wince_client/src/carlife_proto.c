#include "carlife_proto.h"
#include "ce_ws2_dyn.h"

/*
 * CarLife 协议兼容实现 (全动态 WS2 加载版，支持小米 CarWith 车机直连模式)
 */

typedef struct _CL_RUNTIME {
    CE_PROTO_SESSION *session;
    volatile int      running;
    SOCKET            ctrl_listen;
    SOCKET            ctrl_cli;
    SOCKET            video_listen;
    SOCKET            video_cli;
    SOCKET            audio_listen;
    SOCKET            audio_cli;
    SOCKET            touch_listen;
    SOCKET            touch_cli;
    CRITICAL_SECTION  touch_lock;
} CL_RUNTIME;

static CL_RUNTIME g_cl;

static int pb_write_varint(uint8_t *buf, uint32_t val) {
    int n = 0;
    while (val >= 0x80) {
        buf[n++] = (uint8_t)((val & 0x7F) | 0x80);
        val >>= 7;
    }
    buf[n++] = (uint8_t)val;
    return n;
}

static int pb_write_field_u32(uint8_t *buf, uint32_t field_no, uint32_t val) {
    int n = pb_write_varint(buf, (field_no << 3) | 0);
    n += pb_write_varint(buf + n, val);
    return n;
}

static int pb_write_field_str(uint8_t *buf, uint32_t field_no, const char *s) {
    uint32_t slen = (uint32_t)strlen(s);
    int n = pb_write_varint(buf, (field_no << 3) | 2);
    n += pb_write_varint(buf + n, slen);
    memcpy(buf + n, s, slen);
    return n + (int)slen;
}

static SOCKET cl_create_listen_sock(uint16_t port) {
    SOCKET s;
    int reuse = 1;
    struct sockaddr_in addr;

    if (!ce_ws2_is_ready()) return INVALID_SOCKET;
    s = g_ws2.psocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    if (g_ws2.psetsockopt) {
        g_ws2.psetsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = ce_htonl(INADDR_ANY);
    addr.sin_port        = ce_htons(port);

    if (g_ws2.pbind(s, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR ||
        g_ws2.plisten(s, 1) == SOCKET_ERROR) {
        g_ws2.pclosesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

static int cl_sock_recv_exact(SOCKET s, uint8_t *buf, uint32_t len) {
    uint32_t got = 0;
    int n;
    while (got < len && g_cl.running) {
        n = g_ws2.precv(s, (char *)(buf + got), (int)(len - got), 0);
        if (n <= 0) return -1;
        got += (uint32_t)n;
    }
    return (got == len) ? (int)got : -1;
}

static int cl_send_ctrl_msg(SOCKET s, uint32_t service_type, const uint8_t *pb, uint16_t pb_len) {
    uint8_t hdr[8];
    if (!ce_ws2_is_ready() || s == INVALID_SOCKET) return -1;
    ce_write_u16_be(hdr + 0, pb_len);
    ce_write_u16_be(hdr + 2, 0);
    ce_write_u32_be(hdr + 4, service_type);
    if (g_ws2.psend(s, (const char *)hdr, 8, 0) != 8) return -1;
    if (pb_len > 0 && pb) {
        if (g_ws2.psend(s, (const char *)pb, pb_len, 0) != (int)pb_len) return -1;
    }
    return 0;
}

static DWORD WINAPI cl_ctrl_thread(LPVOID param) {
    uint8_t hdr[8];
    uint8_t pb[256];
    int pb_len;
    (void)param;

    while (g_cl.running && g_cl.ctrl_listen != INVALID_SOCKET) {
        fd_set rfds;
        struct timeval tv;
        int r;

        FD_ZERO(&rfds);
        FD_SET(g_cl.ctrl_listen, &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 500000;
        r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        g_cl.ctrl_cli = g_ws2.paccept(g_cl.ctrl_listen, NULL, NULL);
        if (g_cl.ctrl_cli == INVALID_SOCKET) continue;

        pb_len = 0;
        pb_len += pb_write_field_u32(pb + pb_len, 1, 2);
        pb_len += pb_write_field_u32(pb + pb_len, 2, 0);
        cl_send_ctrl_msg(g_cl.ctrl_cli, CL_MSG_CMD_HU_PROTOCOL_VERSION, pb, (uint16_t)pb_len);

        pb_len = 0;
        pb_len += pb_write_field_str(pb + pb_len, 1, "WinCE6");
        pb_len += pb_write_field_str(pb + pb_len, 2, "ZCarlink");
        pb_len += pb_write_field_str(pb + pb_len, 3, g_cl.session->cfg->device_name);
        cl_send_ctrl_msg(g_cl.ctrl_cli, CL_MSG_CMD_HU_INFO, pb, (uint16_t)pb_len);

        if (g_cl.session->cb.on_status_change) {
            g_cl.session->cb.on_status_change(g_cl.session->cb.user_data,
                                              CE_PROTO_CARLIFE,
                                              "CarWith/CarLife Connected", 1);
        }

        while (g_cl.running) {
            uint16_t plen;
            uint32_t stype;
            if (cl_sock_recv_exact(g_cl.ctrl_cli, hdr, 8) < 0) break;
            plen  = ce_read_u16_be(hdr + 0);
            stype = ce_read_u32_be(hdr + 4);
            if (plen > 0) {
                if (plen > g_cl.session->pool->ctrl_rx_cap) break;
                if (cl_sock_recv_exact(g_cl.ctrl_cli, g_cl.session->pool->ctrl_rx_buf, plen) < 0) break;
            }

            if (stype == CL_MSG_CMD_MD_PROTOCOL_VERSION_STATUS) {
                pb_len = 0;
                pb_len += pb_write_field_u32(pb + pb_len, 1, (uint32_t)g_cl.session->cfg->width);
                pb_len += pb_write_field_u32(pb + pb_len, 2, (uint32_t)g_cl.session->cfg->height);
                pb_len += pb_write_field_u32(pb + pb_len, 3, (uint32_t)g_cl.session->cfg->max_fps);
                cl_send_ctrl_msg(g_cl.ctrl_cli, CL_MSG_CMD_VIDEO_ENCODER_INIT, pb, (uint16_t)pb_len);
            } else if (stype == CL_MSG_CMD_VIDEO_ENCODER_INIT_DONE) {
                cl_send_ctrl_msg(g_cl.ctrl_cli, CL_MSG_CMD_VIDEO_ENCODER_START, NULL, 0);
                cl_send_ctrl_msg(g_cl.ctrl_cli, CL_MSG_CMD_GO_TO_FOREGROUND, NULL, 0);
            } else if (stype == CL_MSG_CMD_MD_FEATURE_CONFIG_REQUEST) {
                cl_send_ctrl_msg(g_cl.ctrl_cli, CL_MSG_CMD_HU_FEATURE_CONFIG_RESPONSE, NULL, 0);
            }
        }

        g_ws2.pclosesocket(g_cl.ctrl_cli);
        g_cl.ctrl_cli = INVALID_SOCKET;
        if (g_cl.session->cb.on_status_change) {
            g_cl.session->cb.on_status_change(g_cl.session->cb.user_data,
                                              CE_PROTO_CARLIFE,
                                              "CarWith/CarLife Disconnected", 0);
        }
    }
    return 0;
}

static DWORD WINAPI cl_video_thread(LPVOID param) {
    uint8_t hdr[12];
    (void)param;

    while (g_cl.running && g_cl.video_listen != INVALID_SOCKET) {
        fd_set rfds;
        struct timeval tv;
        int r;

        FD_ZERO(&rfds);
        FD_SET(g_cl.video_listen, &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 500000;
        r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        g_cl.video_cli = g_ws2.paccept(g_cl.video_listen, NULL, NULL);
        if (g_cl.video_cli == INVALID_SOCKET) continue;

        while (g_cl.running) {
            uint32_t plen, stype;
            if (cl_sock_recv_exact(g_cl.video_cli, hdr, 12) < 0) break;
            plen  = ce_read_u32_be(hdr + 0);
            stype = ce_read_u32_be(hdr + 8);
            if (plen > g_cl.session->pool->video_rx_cap) break;
            if (plen > 0) {
                if (cl_sock_recv_exact(g_cl.video_cli, g_cl.session->pool->video_rx_buf, plen) < 0) break;
            }
            if (stype == CL_MSG_VIDEO_DATA && plen > 0 && g_cl.session->cb.on_video_encoded) {
                g_cl.session->cb.on_video_encoded(g_cl.session->cb.user_data,
                                                  2,
                                                  g_cl.session->pool->video_rx_buf, plen);
                g_cl.session->frames_received++;
            }
        }
        g_ws2.pclosesocket(g_cl.video_cli);
        g_cl.video_cli = INVALID_SOCKET;
    }
    return 0;
}

static DWORD WINAPI cl_audio_thread(LPVOID param) {
    uint8_t hdr[12];
    uint8_t pcm_buf[CE_AUDIO_CHUNK_BYTES];
    (void)param;

    while (g_cl.running && g_cl.audio_listen != INVALID_SOCKET) {
        fd_set rfds;
        struct timeval tv;
        int r;

        FD_ZERO(&rfds);
        FD_SET(g_cl.audio_listen, &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 500000;
        r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        g_cl.audio_cli = g_ws2.paccept(g_cl.audio_listen, NULL, NULL);
        if (g_cl.audio_cli == INVALID_SOCKET) continue;

        while (g_cl.running) {
            uint32_t plen, stype;
            if (cl_sock_recv_exact(g_cl.audio_cli, hdr, 12) < 0) break;
            plen  = ce_read_u32_be(hdr + 0);
            stype = ce_read_u32_be(hdr + 8);
            while (plen > 0) {
                uint32_t chunk = (plen > sizeof(pcm_buf)) ? (uint32_t)sizeof(pcm_buf) : plen;
                if (cl_sock_recv_exact(g_cl.audio_cli, pcm_buf, chunk) < 0) {
                    plen = 0;
                    break;
                }
                if (stype == CL_MSG_AUDIO_MEDIA_DATA && g_cl.session->cb.on_audio_pcm &&
                    g_cl.session->cfg->enable_audio) {
                    g_cl.session->cb.on_audio_pcm(g_cl.session->cb.user_data,
                                                  pcm_buf, chunk,
                                                  g_cl.session->cfg->sample_rate,
                                                  g_cl.session->cfg->channels);
                }
                plen -= chunk;
            }
        }
        g_ws2.pclosesocket(g_cl.audio_cli);
        g_cl.audio_cli = INVALID_SOCKET;
    }
    return 0;
}

static DWORD WINAPI cl_touch_thread(LPVOID param) {
    (void)param;
    while (g_cl.running && g_cl.touch_listen != INVALID_SOCKET) {
        fd_set rfds;
        struct timeval tv;
        SOCKET cli;
        int r;

        FD_ZERO(&rfds);
        FD_SET(g_cl.touch_listen, &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 500000;
        r = g_ws2.pselect(0, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        cli = g_ws2.paccept(g_cl.touch_listen, NULL, NULL);
        if (cli == INVALID_SOCKET) continue;

        EnterCriticalSection(&g_cl.touch_lock);
        if (g_cl.touch_cli != INVALID_SOCKET) g_ws2.pclosesocket(g_cl.touch_cli);
        g_cl.touch_cli = cli;
        LeaveCriticalSection(&g_cl.touch_lock);
    }
    return 0;
}

int carlife_start_server_threads(CE_PROTO_SESSION *s) {
    HANDLE h;
    if (!s || !s->cfg->enable_carlife || !ce_ws2_is_ready()) return 0;

    memset(&g_cl, 0, sizeof(g_cl));
    g_cl.session      = s;
    g_cl.running      = 1;
    g_cl.ctrl_cli     = INVALID_SOCKET;
    g_cl.video_cli    = INVALID_SOCKET;
    g_cl.audio_cli    = INVALID_SOCKET;
    g_cl.touch_cli    = INVALID_SOCKET;
    InitializeCriticalSection(&g_cl.touch_lock);

    g_cl.ctrl_listen  = cl_create_listen_sock(s->cfg->carlife_ctrl_port);
    g_cl.video_listen = cl_create_listen_sock(s->cfg->carlife_video_port);
    g_cl.audio_listen = cl_create_listen_sock(s->cfg->carlife_audio_port);
    g_cl.touch_listen = cl_create_listen_sock(s->cfg->carlife_touch_port);

    h = CreateThread(NULL, 32768, cl_ctrl_thread, NULL, 0, NULL);  if (h) CloseHandle(h);
    h = CreateThread(NULL, 32768, cl_video_thread, NULL, 0, NULL); if (h) CloseHandle(h);
    h = CreateThread(NULL, 32768, cl_audio_thread, NULL, 0, NULL); if (h) CloseHandle(h);
    h = CreateThread(NULL, 16384, cl_touch_thread, NULL, 0, NULL); if (h) CloseHandle(h);
    return 0;
}

void carlife_stop_server_threads(void) {
    if (!g_cl.running) return;
    g_cl.running = 0;
    if (g_ws2.pclosesocket) {
        if (g_cl.ctrl_listen != INVALID_SOCKET)  { g_ws2.pclosesocket(g_cl.ctrl_listen);  g_cl.ctrl_listen = INVALID_SOCKET; }
        if (g_cl.video_listen != INVALID_SOCKET) { g_ws2.pclosesocket(g_cl.video_listen); g_cl.video_listen = INVALID_SOCKET; }
        if (g_cl.audio_listen != INVALID_SOCKET) { g_ws2.pclosesocket(g_cl.audio_listen); g_cl.audio_listen = INVALID_SOCKET; }
        if (g_cl.touch_listen != INVALID_SOCKET) { g_ws2.pclosesocket(g_cl.touch_listen); g_cl.touch_listen = INVALID_SOCKET; }
        if (g_cl.ctrl_cli != INVALID_SOCKET)     { g_ws2.pclosesocket(g_cl.ctrl_cli);     g_cl.ctrl_cli = INVALID_SOCKET; }
        if (g_cl.video_cli != INVALID_SOCKET)    { g_ws2.pclosesocket(g_cl.video_cli);    g_cl.video_cli = INVALID_SOCKET; }
        if (g_cl.audio_cli != INVALID_SOCKET)    { g_ws2.pclosesocket(g_cl.audio_cli);    g_cl.audio_cli = INVALID_SOCKET; }
        if (g_cl.touch_cli != INVALID_SOCKET)    { g_ws2.pclosesocket(g_cl.touch_cli);    g_cl.touch_cli = INVALID_SOCKET; }
    }
    DeleteCriticalSection(&g_cl.touch_lock);
}

int carlife_send_touch(CE_TOUCH_ACTION action, uint16_t x, uint16_t y) {
    uint8_t pb[32];
    int pb_len = 0;
    uint32_t stype = CL_MSG_TOUCH_ACTION;
    int ret = -1;

    if (!g_cl.running || !ce_ws2_is_ready()) return -1;
    if (action == CE_TOUCH_DOWN)      stype = CL_MSG_TOUCH_ACTION_DOWN;
    else if (action == CE_TOUCH_MOVE) stype = CL_MSG_TOUCH_ACTION_MOVE;
    else if (action == CE_TOUCH_UP)   stype = CL_MSG_TOUCH_ACTION_UP;

    pb_len += pb_write_field_u32(pb + pb_len, 1, (uint32_t)x);
    pb_len += pb_write_field_u32(pb + pb_len, 2, (uint32_t)y);

    EnterCriticalSection(&g_cl.touch_lock);
    if (g_cl.touch_cli != INVALID_SOCKET) {
        ret = cl_send_ctrl_msg(g_cl.touch_cli, stype, pb, (uint16_t)pb_len);
    }
    LeaveCriticalSection(&g_cl.touch_lock);
    return ret;
}

int carlife_send_key(CE_KEY_CODE key) {
    uint8_t pb[16];
    int pb_len = 0;
    uint32_t cl_key = 0x01;
    int ret = -1;

    if (!g_cl.running || !ce_ws2_is_ready()) return -1;
    if (key == CE_KEY_BACK)       cl_key = 0x0E;
    else if (key == CE_KEY_VOICE) cl_key = 0x1A;
    else if (key == CE_KEY_NEXT)  cl_key = 0x10;
    else if (key == CE_KEY_PREV)  cl_key = 0x11;

    pb_len += pb_write_field_u32(pb + pb_len, 1, cl_key);

    EnterCriticalSection(&g_cl.touch_lock);
    if (g_cl.touch_cli != INVALID_SOCKET) {
        ret = cl_send_ctrl_msg(g_cl.touch_cli, CL_MSG_TOUCH_CAR_HARD_KEY, pb, (uint16_t)pb_len);
    }
    LeaveCriticalSection(&g_cl.touch_lock);
    return ret;
}
