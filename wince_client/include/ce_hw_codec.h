/*
 * ce_hw_codec.h - Universal WinCE 5.0/6.0/7.0 Hardware Video Decoder Engine
 * Author: EVOLZ
 *
 * Multi-tier universal hardware decode manager (zero static non-COREDLL imports):
 *   Tier 1: External SoC plugin (ce_decoder.dll v2 / v1)
 *   Tier 2: Universal WinCE DMO Hardware H.264 Decoder (IMediaObject)
 *   Tier 3: Universal WinCE DirectShow Hardware H.264 Filter (IBaseFilter)
 *   Tier 4: Safe automatic fallback to built-in ARMv4I Fast-JPEG + Tile-RLE
 */
#ifndef CE_HW_CODEC_H
#define CE_HW_CODEC_H

#include "ce_platform.h"
#include "ce_decoder_abi.h"

typedef enum _CE_HW_BACKEND {
    CE_HW_BACKEND_NONE       = 0,
    CE_HW_BACKEND_PLUGIN_V2  = 1,
    CE_HW_BACKEND_PLUGIN_V1  = 2,
    CE_HW_BACKEND_DMO_H264   = 3,
    CE_HW_BACKEND_DSHOW_H264 = 4
} CE_HW_BACKEND;

typedef struct _CE_HW_CODEC CE_HW_CODEC;

/* Create & probe universal hardware video decoders (returns NULL only on OOM) */
CE_HW_CODEC *ce_hw_codec_create(int enable_hw, int max_w, int max_h);
void         ce_hw_codec_destroy(CE_HW_CODEC *hw);

/* Query active backend capabilities */
int           ce_hw_codec_has_h264(const CE_HW_CODEC *hw);
int           ce_hw_codec_has_mjpeg(const CE_HW_CODEC *hw);
int           ce_hw_codec_is_flyaudio(const CE_HW_CODEC *hw);
CE_HW_BACKEND ce_hw_codec_get_backend(const CE_HW_CODEC *hw);
const char   *ce_hw_codec_get_name(const CE_HW_CODEC *hw);

/* Decode H.264 (codec_type=2) or MJPEG (codec_type=1) directly into RGB565 framebuffer.
 * Returns 0 on success (writes decoded width/height into out_w and out_h), < 0 on failure. */
int ce_hw_codec_decode_rgb565(CE_HW_CODEC *hw,
                              uint8_t codec_type,
                              const uint8_t *in_data,
                              uint32_t in_len,
                              uint16_t *dst_rgb565,
                              int dst_stride_px,
                              int dst_max_w,
                              int dst_max_h,
                              int *out_w,
                              int *out_h);

/* Fast ARMv4I fixed-point pixel format converter -> RGB565 */
void ce_hw_convert_to_rgb565(const CE_HWDEC_FRAME *src,
                             uint16_t *dst_rgb565,
                             int dst_stride_px,
                             int dst_max_w,
                             int dst_max_h,
                             int *out_w,
                             int *out_h);

#endif /* CE_HW_CODEC_H */
