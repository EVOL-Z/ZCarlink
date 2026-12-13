#ifndef CE_JPEG_H
#define CE_JPEG_H

#include <stdint.h>

/*
 * 超轻量纯整型 Baseline JPEG -> RGB565 解码器 (专为 WinCE 6.0 ARMv4I 设计):
 *   - 零浮点、零动态内存分配、零额外系统 DLL 依赖
 *   - 支持 Android Bitmap.compress(JPEG) 生成的标准 4:2:0 / 4:2:2 / 4:4:4 / 灰度 Baseline JPEG
 *   - 直接写入目标 RGB565 帧缓冲 (带 stride 与边界裁切)，0 额外拷贝
 * 返回: 0 成功，负值失败；out_w/out_h 返回实际解码宽高
 */
int ce_jpeg_decode_rgb565(const uint8_t *jpg, uint32_t jpg_len,
                          uint16_t *dst_rgb565, int dst_stride, int dst_w, int dst_h,
                          int *out_w, int *out_h);

#endif /* CE_JPEG_H */
