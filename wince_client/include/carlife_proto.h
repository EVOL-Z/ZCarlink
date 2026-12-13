#ifndef CARLIFE_PROTO_H
#define CARLIFE_PROTO_H

#include "protocol.h"

/*
 * CarLife 协议兼容层 (用于小米 CarWith 车机模式直连)
 * 协议说明:
 *   - 控制通道 TCP 7240, 视频通道 TCP 8240, 音频通道 TCP 9240, 触控通道 TCP 9340
 *   - 控制帧头 8 字节 (大端):
 *       [0..1] payload_len (uint16)
 *       [2..3] reserved    (uint16 = 0)
 *       [4..7] service_type (uint32)
 *   - 媒体帧头 12 字节 (大端):
 *       [0..3] payload_len (uint32)
 *       [4..7] timestamp   (uint32)
 *       [8..11] service_type (uint32)
 */

/* 核心 CarLife 控制消息 ID */
#define CL_MSG_CMD_HU_PROTOCOL_VERSION           0x00010001UL
#define CL_MSG_CMD_MD_PROTOCOL_VERSION_STATUS    0x00010002UL
#define CL_MSG_CMD_HU_INFO                       0x00010003UL
#define CL_MSG_CMD_MD_INFO                       0x00010004UL
#define CL_MSG_CMD_VIDEO_ENCODER_INIT            0x00010007UL
#define CL_MSG_CMD_VIDEO_ENCODER_INIT_DONE       0x00010008UL
#define CL_MSG_CMD_VIDEO_ENCODER_START           0x00010009UL
#define CL_MSG_CMD_VIDEO_ENCODER_PAUSE           0x0001000AUL
#define CL_MSG_CMD_VIDEO_ENCODER_FRAME_RATE      0x0001000CUL
#define CL_MSG_CMD_GO_TO_FOREGROUND              0x00010018UL
#define CL_MSG_CMD_GO_TO_BACKGROUND              0x00010019UL
#define CL_MSG_CMD_HU_FEATURE_CONFIG_RESPONSE    0x00010035UL
#define CL_MSG_CMD_MD_FEATURE_CONFIG_REQUEST     0x00010036UL

/* 媒体与触控消息 ID */
#define CL_MSG_VIDEO_DATA                        0x00020001UL
#define CL_MSG_VIDEO_HEARTBEAT                   0x00020002UL
#define CL_MSG_AUDIO_MEDIA_INIT                  0x00030001UL
#define CL_MSG_AUDIO_MEDIA_DATA                  0x00030004UL
#define CL_MSG_TOUCH_ACTION                      0x00060001UL
#define CL_MSG_TOUCH_ACTION_DOWN                 0x00060002UL
#define CL_MSG_TOUCH_ACTION_UP                   0x00060003UL
#define CL_MSG_TOUCH_ACTION_MOVE                 0x00060004UL
#define CL_MSG_TOUCH_CAR_HARD_KEY                0x00060008UL

int carlife_start_server_threads(CE_PROTO_SESSION *s);
void carlife_stop_server_threads(void);
int carlife_send_touch(CE_TOUCH_ACTION action, uint16_t x, uint16_t y);
int carlife_send_key(CE_KEY_CODE key);

#endif /* CARLIFE_PROTO_H */
