#ifndef TRANSPORT_H
#define TRANSPORT_H

#include "ce_platform.h"
#include "config.h"

/*
 * 统一传输层抽象 (Wi-Fi TCP/UDP / USB 串口&Bulk&ADB / 经典蓝牙 RFCOMM SPP)
 */

typedef enum _CE_LINK_TYPE {
    CE_LINK_NONE = 0,
    CE_LINK_WIFI = 1,
    CE_LINK_USB  = 2,
    CE_LINK_BT   = 3
} CE_LINK_TYPE;

typedef enum _CE_LINK_STATE {
    CE_LINK_IDLE       = 0,
    CE_LINK_LISTENING  = 1,
    CE_LINK_CONNECTING = 2,
    CE_LINK_CONNECTED  = 3,
    CE_LINK_ERROR      = 4
} CE_LINK_STATE;

typedef struct _CE_TRANSPORT CE_TRANSPORT;

typedef struct _CE_TRANSPORT_OPS {
    int  (*open)(CE_TRANSPORT *t, const CE_CONFIG *cfg);
    void (*close)(CE_TRANSPORT *t);
    int  (*accept_or_connect)(CE_TRANSPORT *t, uint32_t timeout_ms);
    int  (*send_bytes)(CE_TRANSPORT *t, const uint8_t *buf, uint32_t len);
    int  (*recv_bytes)(CE_TRANSPORT *t, uint8_t *buf, uint32_t max_len, uint32_t timeout_ms);
    void (*disconnect_client)(CE_TRANSPORT *t);
} CE_TRANSPORT_OPS;

struct _CE_TRANSPORT {
    CE_LINK_TYPE            type;
    volatile CE_LINK_STATE  state;
    const CE_TRANSPORT_OPS *ops;
    void                   *priv;
    char                    peer_info[64];
};

/* Wi-Fi 传输层 (TCP 服务 + UDP 局域网自动发现广播) */
int  ce_transport_wifi_init(CE_TRANSPORT *t);
int  ce_wifi_start_discovery_beacon(const CE_CONFIG *cfg, volatile int *stop_flag);

/* USB 传输层 (支持 WinCE USB 串口/Bulk 驱动 & ADB TCP 本地回环转发) */
int  ce_transport_usb_init(CE_TRANSPORT *t);
int  ce_usb_exec_adb_shell(const char *cmd);

/* 经典蓝牙 SPP/RFCOMM 传输层 (支持 WinCE 6 蓝牙发现 + 热点参数握手) */
int  ce_transport_bt_init(CE_TRANSPORT *t);

/* 精确读取指定字节数辅助函数 */
int  ce_transport_recv_exact(CE_TRANSPORT *t, uint8_t *buf, uint32_t len, uint32_t timeout_ms);

#endif /* TRANSPORT_H */
