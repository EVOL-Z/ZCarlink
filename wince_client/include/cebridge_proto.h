#ifndef CEBRIDGE_PROTO_H
#define CEBRIDGE_PROTO_H

#include "protocol.h"

/*
 * CEBridge - 专为 WinCE 6 (<128MB RAM) + Android 10~17 设计的超轻量投屏协议
 * 帧头固定 12 字节 (小端):
 *   [0..3]  magic       = 'C','E','C','L' (0x4C434543)
 *   [4..5]  msg_type    = CEB_MSG_*
 *   [6..7]  flags       = 标志位 (如 bit0=帧结束立即刷新屏幕)
 *   [8..11] payload_len = 负载字节数
 */

#define CEB_MAGIC              0x4C434543UL /* "CECL" */
#define CEB_HDR_SIZE           12

#define CEB_MSG_HELLO          0x0001  /* 手机 -> 车机: 握手与版本 */
#define CEB_MSG_HELLO_ACK      0x0002  /* 车机 -> 手机: 返回屏幕宽高、FPS、解码能力 */
#define CEB_MSG_VIDEO_TILE_RLE 0x0010  /* 手机 -> 车机: 增量 Tile RGB565 RLE 帧块 */
#define CEB_MSG_VIDEO_RAW565   0x0011  /* 手机 -> 车机: 完整 RGB565 帧 */
#define CEB_MSG_VIDEO_MJPEG    0x0012  /* 手机 -> 车机: MJPEG 帧 */
#define CEB_MSG_VIDEO_H264     0x0013  /* 手机 -> 车机: H.264 Baseline 帧 */
#define CEB_MSG_AUDIO_PCM      0x0020  /* 手机 -> 车机: PCM 音频块 */
#define CEB_MSG_TOUCH          0x0030  /* 车机 -> 手机: 触控反控事件 */
#define CEB_MSG_KEY            0x0031  /* 车机 -> 手机: 物理/虚拟按键事件 */
#define CEB_MSG_HEARTBEAT      0x0040  /* 双向心跳 */
#define CEB_MSG_WIFI_HANDOFF   0x0050  /* 蓝牙通道下发 Wi-Fi 热点连接信息 */
#define CEB_MSG_ADB_SHELL      0x0052  /* 手机 -> 车机: 免 Root 执行 ADB shell (独立屏投放/跨屏触控) */

#define CEB_FLAG_COMMIT_FRAME  0x0001  /* 本包完成后立即 BitBlt 刷新屏幕 */
#define CEB_FLAG_HB_ACK        0x0002  /* 心跳应答标志，收到带此标志的心跳不再回复，杜绝乒乓风暴 */

int cebridge_handle_session(CE_PROTO_SESSION *s, const uint8_t *first4);
int cebridge_send_touch(CE_PROTO_SESSION *s, CE_TOUCH_ACTION action, uint16_t x, uint16_t y);
int cebridge_send_key(CE_PROTO_SESSION *s, CE_KEY_CODE key);

#endif /* CEBRIDGE_PROTO_H */
