#ifndef ADB_USB_H
#define ADB_USB_H

#include "ce_platform.h"

/*
 * WinCE 6.0 原生 USB ADB Host 协议栈 (适配 SiRF Atlas V adb_driver.dll -> ADB1:)
 * 功能:
 *   1. 自动注册/激活同目录或 \Windows\adb_driver.dll 到 WinCE 6.0 USB Host 注册表
 *      (Drivers\USB\LoadClients\Default\Default\255_66_1\ADB_Class，通配所有品牌安卓机)
 *   2. 完整实现 Android 10~17 ADB 握手与 RSA-2048 AUTH 认证 (首次弹窗确认，后续永久免弹窗)
 *   3. 自动通过 OPEN "tcp:52888" 建立到手机端 ZCarlink+ 本地端口的双向高速有线隧道
 *   4. 内置 512 字节 USB ZLP 规避与 OKAY 流控，确保 WinCE USB Host 零卡死
 */

#define ADB_CMD_SYNC  0x434E5953U
#define ADB_CMD_CNXN  0x4E584E43U
#define ADB_CMD_AUTH  0x48545541U
#define ADB_CMD_OPEN  0x4E45504FU
#define ADB_CMD_OKAY  0x59414B4FU
#define ADB_CMD_CLSE  0x45534C43U
#define ADB_CMD_WRTE  0x45545257U

#define ADB_VERSION   0x01000000U
#define ADB_MAXDATA   4096U

#define ADB_AUTH_TOKEN        1U
#define ADB_AUTH_SIGNATURE    2U
#define ADB_AUTH_RSAPUBLICKEY 3U

#define ADB_RX_BUF_SIZE       16384U

typedef struct _ADB_HEADER {
    uint32_t command;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t data_length;
    uint32_t data_check;
    uint32_t magic;
} ADB_HEADER;

typedef struct _ADB_USB_CTX {
    HANDLE           h_dev;
    int              cnxn_ready;
    int              stream_open;
    uint32_t         maxdata;
    uint32_t         local_id;
    uint32_t         remote_id;
    uint32_t         shell_next_id;
    volatile LONG    tx_ready;
    CRITICAL_SECTION tx_lock;
    CRITICAL_SECTION wrte_lock;

    uint8_t          rx_buf[ADB_RX_BUF_SIZE];
    uint32_t         rx_head;
    uint32_t         rx_tail;

    char             status_text[96];
} ADB_USB_CTX;

/* 启动时自动注册同目录或 \Windows\ 下的 adb_driver.dll；disable_foreign=1 时临时停用其它软件的 ADB 驱动 */
int  adb_ensure_driver_registered(int disable_foreign);

/* 退出时删除本程序临时创建的厂商级 LoadClients 键，并恢复被临时停用的其它驱动键 */
void adb_unregister_vendor_keys(void);

/* 扫描 HKLM\Drivers\Active，识别 ADBn: 设备归属；返回 ADB 设备数量 */
int  adb_refresh_active_devices(void);
int  adb_find_our_device(char *out, int n);
int  adb_device_is_foreign(const char *name);
int  adb_foreign_count(void);

void adb_ctx_init(ADB_USB_CTX *ctx);
void adb_ctx_destroy(ADB_USB_CTX *ctx);

/* 绑定已打开的 ADB1: 句柄并执行 CNXN + AUTH 握手 */
int  adb_usb_handshake(ADB_USB_CTX *ctx, HANDLE h_dev);

/* 在已认证的 ADB 通道上打开到手机 tcp:<port> 的端口转发流 */
int  adb_usb_open_tcp(ADB_USB_CTX *ctx, uint16_t port);

/* 仅关闭当前 tcp 转发流，保留 CNXN 认证态以便秒级重连 */
void adb_usb_close_stream(ADB_USB_CTX *ctx);

/* 重置整个 ADB 会话 (USB 线拔出或底层错误时调用) */
void adb_usb_reset(ADB_USB_CTX *ctx);

/* 在已建立的 ADB tcp 流上收发 ZCarlink 二进制字节流 */
int  adb_usb_stream_send(ADB_USB_CTX *ctx, const uint8_t *buf, uint32_t len);
int  adb_usb_stream_recv(ADB_USB_CTX *ctx, uint8_t *buf, uint32_t max_len);

/* 纯 C RSA-2048 PKCS#1 v1.5 SHA-1 签名 (可供单测直接验证) */
void adb_rsa_sign_token(const uint8_t token[20], uint8_t sig_out[256]);

/* 在已认证的 ADB 通道上执行免 Root shell 命令 (单次 OPEN "shell:<cmd>") */
int  adb_usb_shell_exec(ADB_USB_CTX *ctx, const char *cmd);

/* 获取当前 USB ADB 状态文本 (供 UI 展示) */
void adb_get_global_status(char *out, size_t max_len);

#endif /* ADB_USB_H */
