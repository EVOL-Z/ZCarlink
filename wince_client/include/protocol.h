#ifndef PROTOCOL_H
#define PROTOCOL_H

#include "ce_platform.h"
#include "config.h"
#include "transport.h"
#include "mem_pool.h"

/*
 * 多协议统一接口
 * 支持:
 *   1. CEBridge (通用超轻量协议，适配 Android 10~17 配套端，Tile-RLE RGB565 / MJPEG)
 *   2. CarLife  (兼容百度 CarLife 通道，可直连小米 CarWith 车机模式)
 *   3. ICCOA    (ICCOA CarLink 协议状态机与 HAL 适配接口预留)
 */

typedef enum _CE_PROTO_ID {
    CE_PROTO_UNKNOWN  = 0,
    CE_PROTO_CEBRIDGE = 1,
    CE_PROTO_CARLIFE  = 2,
    CE_PROTO_ICCOA    = 3
} CE_PROTO_ID;

typedef enum _CE_TOUCH_ACTION {
    CE_TOUCH_DOWN = 0,
    CE_TOUCH_MOVE = 1,
    CE_TOUCH_UP   = 2
} CE_TOUCH_ACTION;

typedef enum _CE_KEY_CODE {
    CE_KEY_HOME  = 1,
    CE_KEY_BACK  = 2,
    CE_KEY_VOICE = 3,
    CE_KEY_NEXT  = 4,
    CE_KEY_PREV  = 5,
    CE_KEY_NAV        = 10,
    CE_KEY_MUSIC      = 11,
    CE_KEY_APPS       = 12,
    CE_KEY_DISCONNECT = 99
} CE_KEY_CODE;

/* 协议层向渲染/音频/UI 层的回调 */
typedef struct _CE_PROTO_CALLBACKS {
    void *user_data;
    void (*on_status_change)(void *ud, CE_PROTO_ID proto, const char *status_text, int connected);
    void (*on_video_tile_rle)(void *ud, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                              const uint8_t *rle_data, uint32_t rle_len);
    void (*on_video_raw_rgb565)(void *ud, uint16_t w, uint16_t h,
                                const uint8_t *pixels, uint32_t len);
    void (*on_video_encoded)(void *ud, uint8_t codec_type, const uint8_t *data, uint32_t len);
    void (*on_audio_pcm)(void *ud, const uint8_t *pcm, uint32_t len, uint32_t sample_rate, uint16_t ch);
    void (*on_frame_commit)(void *ud);
    void (*on_phone_status)(void *ud, int batt_pct, int charging, int sig_bars, int net_type, int sig2_bars);
} CE_PROTO_CALLBACKS;

typedef struct _CE_PROTO_SESSION {
    CE_PROTO_ID         active_proto;
    const CE_CONFIG    *cfg;
    CE_FRAME_POOL      *pool;
    CE_TRANSPORT       *transport;
    CE_PROTO_CALLBACKS  cb;
    CRITICAL_SECTION    tx_lock;      /* 串行化并发 send，防止触控回传与心跳/ACK 字节交错 */
    CRITICAL_SECTION    session_lock; /* 防止 Wi-Fi/USB/BT 三通道线程并发覆盖同一会话 */
    volatile int        running;
    uint32_t            last_rx_tick;
    uint32_t            frames_received;
    uint32_t            bytes_received;
    /* 实时性能遥测 (通过心跳 ACK 回传手机端，驱动闭环自适应画质与帧率) */
    uint32_t            avg_decode_ms_q4; /* EMA 平滑解码耗时 (Q4 定点: 值/16 = ms) */
    uint32_t            fps_window_tick;
    uint32_t            fps_window_frames;
    uint16_t            actual_fps_x10;
    int                 hw_h264_ready;    /* 1 = 车机已就绪通用 H.264 硬件解码 (HELLO_ACK caps bit7=0x80) */
} CE_PROTO_SESSION;

/* 协议管理器入口 */
int  ce_proto_session_init(CE_PROTO_SESSION *s, const CE_CONFIG *cfg,
                           CE_FRAME_POOL *pool, const CE_PROTO_CALLBACKS *cb);
void ce_proto_session_destroy(CE_PROTO_SESSION *s);
int  ce_proto_run_session(CE_PROTO_SESSION *s, CE_TRANSPORT *t);
int  ce_proto_send_touch(CE_PROTO_SESSION *s, CE_TOUCH_ACTION action, uint16_t x, uint16_t y);
int  ce_proto_send_key(CE_PROTO_SESSION *s, CE_KEY_CODE key);
void ce_proto_stop(CE_PROTO_SESSION *s);

#endif /* PROTOCOL_H */
