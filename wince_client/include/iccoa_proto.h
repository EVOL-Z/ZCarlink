#ifndef ICCOA_PROTO_H
#define ICCOA_PROTO_H

#include "protocol.h"

/*
 * ICCOA CarLink 协议抽象与预留适配层
 * 说明:
 *   ICCOA CarLink 原生无线连接需要:
 *     1) BLE 4.0+ GATT 广播发现
 *     2) ICCOA 联盟 OEM 证书双向认证
 *     3) 5GHz Wi-Fi P2P / SoftAP 协商
 *   在 WinCE 6 老车机上，本模块提供完整协议状态机与 HAL 适配接口:
 *     - 模式 0: 预留本地协议状态机 (接入官方 OEM SDK/证书后直接激活)
 *     - 模式 1: 外部 USB 互联盒子透传模式 (将 BLE/P2P/证书认证卸载到外部盒子)
 */

#define ICCOA_MAGIC_0           0x49 /* 'I' */
#define ICCOA_MAGIC_1           0x43 /* 'C' */
#define ICCOA_PROTO_VER         0x02

typedef enum _ICCOA_STATE {
    ICCOA_STATE_IDLE = 0,
    ICCOA_STATE_BLE_ADVERTISING,
    ICCOA_STATE_AUTH_CHALLENGE,
    ICCOA_STATE_WIFI_P2P_NEGO,
    ICCOA_STATE_STREAMING,
    ICCOA_STATE_DONGLE_PASSTHROUGH,
    ICCOA_STATE_ERROR
} ICCOA_STATE;

typedef enum _ICCOA_SVC_ID {
    ICCOA_SVC_AUTH      = 0x01,
    ICCOA_SVC_CONTROL   = 0x02,
    ICCOA_SVC_VIDEO     = 0x03,
    ICCOA_SVC_AUDIO     = 0x04,
    ICCOA_SVC_UIBC      = 0x05, /* 触控回传 (User Interface Back-Channel) */
    ICCOA_SVC_HEARTBEAT = 0x06
} ICCOA_SVC_ID;

/* HAL 适配接口: 接入外部 ICCOA 盒子或官方认证库时实现此回调表 */
typedef struct _ICCOA_HAL_OPS {
    int (*ble_start_adv)(const char *device_name, const uint8_t *mfg_data, uint16_t len);
    int (*auth_sign_challenge)(const uint8_t *nonce, uint16_t nonce_len,
                               uint8_t *sig_out, uint16_t *sig_len);
    int (*wifi_p2p_get_params)(char *ssid_out, char *psk_out, char *ip_out, uint16_t *port_out);
} ICCOA_HAL_OPS;

typedef struct _ICCOA_CONTEXT {
    ICCOA_STATE         state;
    int                 mode; /* 0=内置预留, 1=外部盒子透传 */
    const ICCOA_HAL_OPS *hal;
    uint16_t            seq_no;
} ICCOA_CONTEXT;

void iccoa_init(ICCOA_CONTEXT *ctx, int mode, const ICCOA_HAL_OPS *hal);
int  iccoa_handle_session(CE_PROTO_SESSION *s, ICCOA_CONTEXT *ctx, const uint8_t *first4);
int  iccoa_send_uibc_touch(CE_PROTO_SESSION *s, ICCOA_CONTEXT *ctx,
                           CE_TOUCH_ACTION action, uint16_t x, uint16_t y);
const char *iccoa_state_str(ICCOA_STATE st);

#endif /* ICCOA_PROTO_H */
