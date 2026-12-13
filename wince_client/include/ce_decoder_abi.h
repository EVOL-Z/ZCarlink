/*
 * ce_decoder_abi.h - ZCarlink Open-Source WinCE Hardware Decoder Plugin ABI (v2)
 * Author: EVOLZ
 * License: MIT
 *
 * Allows any WinCE 5.0/6.0/7.0 SoC BSP developer (SiRF Atlas V / Prima2,
 * MediaTek MT3360, Telechips TCC89xx, Samsung S3C6410, Freescale i.MX, etc.)
 * to drop a custom hardware VPU wrapper DLL named "ce_decoder.dll" next to
 * ZCarlink_USB.exe / ZCarlink_WiFi.exe without modifying the main executable.
 *
 * Built-in universal backends (DMO IMediaObject + DirectShow IBaseFilter) are
 * tried automatically if ce_decoder.dll is not present.
 */
#ifndef CE_DECODER_ABI_H
#define CE_DECODER_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Supported input bitstream codecs */
#define CE_CODEC_MJPEG      1
#define CE_CODEC_H264       2

/* Supported decoded output pixel formats (converted to RGB565 automatically by ZCarlink) */
#define CE_PIXFMT_RGB565    0   /* 16-bit LE RGB565, top-down, stride = out_w * 2 */
#define CE_PIXFMT_I420      1   /* Planar YUV 4:2:0 (Y, then U, then V) */
#define CE_PIXFMT_YV12      2   /* Planar YUV 4:2:0 (Y, then V, then U) */
#define CE_PIXFMT_NV12      3   /* Semi-planar YUV 4:2:0 (Y, then interleaved UV) */
#define CE_PIXFMT_YUY2      4   /* Packed YUYV 4:2:2 (Y0 U0 Y1 V0) */
#define CE_PIXFMT_RGB24     5   /* 24-bit BGR (bottom-up if stride < 0) */
#define CE_PIXFMT_RGB32     6   /* 32-bit BGRA/BGRX */

/* Capability bitmask returned by ce_hwdec_query() */
#define CE_HWDEC_CAP_MJPEG  0x01U
#define CE_HWDEC_CAP_H264   0x02U

typedef struct _CE_HWDEC_FRAME {
    uint8_t *plane[3];      /* Plane pointers (RGB565/YUY2 use plane[0] only) */
    int      stride[3];     /* Bytes per row per plane (negative = bottom-up DIB) */
    int      width;         /* Decoded visible width */
    int      height;        /* Decoded visible height */
    int      pixfmt;        /* CE_PIXFMT_* */
} CE_HWDEC_FRAME;

/* v2 Plugin Exports (recommended) */
typedef uint32_t    (*PFN_CE_HWDEC_QUERY)(void);
typedef const char* (*PFN_CE_HWDEC_NAME)(void);
typedef void*       (*PFN_CE_HWDEC_OPEN)(int codec_type, int max_w, int max_h);
typedef int         (*PFN_CE_HWDEC_DECODE)(void *ctx, const uint8_t *in_data, uint32_t in_len,
                                           CE_HWDEC_FRAME *out_frame);
typedef void        (*PFN_CE_HWDEC_CLOSE)(void *ctx);

/* Legacy v1 Plugin Export (backward compatible) */
typedef int         (*PFN_EXT_DECODE_RGB565)(uint8_t codec_type, const uint8_t *in_data,
                                             uint32_t in_len, uint16_t *out_rgb565,
                                             int out_w, int out_h);

#ifdef __cplusplus
}
#endif

#endif /* CE_DECODER_ABI_H */
