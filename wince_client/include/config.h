#ifndef CONFIG_H
#define CONFIG_H

#include "ce_platform.h"

typedef enum _CE_TRANSPORT_PREF {
    CE_PREF_AUTO = 0,
    CE_PREF_WIFI = 1,
    CE_PREF_USB  = 2,
    CE_PREF_BT   = 3
} CE_TRANSPORT_PREF;

typedef struct _CE_CONFIG {
    /* [Display] */
    int width;
    int height;
    int max_fps;
    int fullscreen;
    int auto_adapt;          /* 1 = 按车机实际屏幕分辨率与内存自动适配最佳分辨率与帧率 (默认) */
    int enable_hw_decode;    /* 1 = 自动探测并调用通用硬件解码 (ce_decoder.dll / DMO / DirectShow H.264) */
    int touch_offset_x;
    int touch_offset_y;
    int language;            /* 0 = 中文 (默认), 1 = English */

    /* [Memory] */
    int video_buffer_kb;
    int audio_buffers;
    int use_rgb565;

    /* [Transport] */
    CE_TRANSPORT_PREF preferred_mode;
    uint16_t wifi_port;
    uint16_t discovery_port;
    uint16_t carlife_ctrl_port;
    uint16_t carlife_video_port;
    uint16_t carlife_audio_port;
    uint16_t carlife_touch_port;
    char     usb_device[32];
    uint32_t usb_baud_rate;
    uint8_t  bt_rfcomm_channel;
    char     device_name[48];
    int      disable_foreign_adb; /* 1 = 运行期间临时停用其它互联软件的 ADB 驱动 (默认) */

    /* [Protocol] */
    int enable_cebridge;
    int enable_carlife;
    int enable_iccoa;
    int iccoa_mode;

    /* [Audio] */
    int      enable_audio;
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits_per_sample;
} CE_CONFIG;

void ce_config_set_defaults(CE_CONFIG *cfg);
int  ce_config_load_from_file(CE_CONFIG *cfg, const WCHAR *ini_path);
int  ce_config_save_to_file(const CE_CONFIG *cfg, const WCHAR *ini_path);
void ce_config_get_exe_dir_ini(WCHAR *out_path, size_t max_chars);

#endif /* CONFIG_H */
