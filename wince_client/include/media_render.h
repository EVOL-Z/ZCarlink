#ifndef MEDIA_RENDER_H
#define MEDIA_RENDER_H

#include "ce_platform.h"
#include "ce_hw_codec.h"
#include "ce_hw_gpu.h"

/*
 * 超低内存帧缓冲与零除法高速解码渲染器:
 *   - 强制 16-bit RGB565 DIBSection (800x480 仅占 750KB 物理内存!)
 *   - 内置 ARMv4I 零除法/零取模 Tile-RLE RGB565 解码器 (速度提升 5~10x)
 *   - 内置脏矩形 (Dirty Rect) 局部 BitBlt 刷新，大幅降低 GWES 总线带宽占用
 *   - 预留可选外部 H.264/MJPEG 动态库解码接口 (ce_decoder.dll)
 */

typedef struct _CE_RENDERER {
    int              width;
    int              height;
    int              content_w;   /* 实际视频帧宽 (如停靠栏开启时为 736，实现 1:1 零拉伸 BitBlt) */
    int              content_h;
    HDC              mem_dc;
    HBITMAP          dib_bmp;
    HBITMAP          old_bmp;
    uint16_t        *fb_rgb565;   /* 直接指向 DIBSection 像素首地址 */
    CRITICAL_SECTION fb_lock;
    CE_HW_CODEC     *hw_codec;    /* 通用多级硬件视频解码引擎 (Plugin / DMO / DirectShow) */
    CE_HW_GPU       *hw_gpu;      /* 硬件 GPU 渲染引擎 (飞歌 PowerVR / 通用 OpenGL ES 1.1) */

    /* 脏矩形追踪，用于局部 BitBlt / GPU 纹理局部上传 */
    int              has_dirty;
    int              dirty_x0;
    int              dirty_y0;
    int              dirty_x1;
    int              dirty_y1;
} CE_RENDERER;

int         ce_render_init(CE_RENDERER *r, HWND hwnd, int width, int height);
int         ce_render_init_ex(CE_RENDERER *r, HWND hwnd, int width, int height, int enable_hw_decode);
void        ce_render_destroy(CE_RENDERER *r);
int         ce_render_has_hw_h264(const CE_RENDERER *r);
int         ce_render_has_hw_gpu(const CE_RENDERER *r);
int         ce_render_is_flyaudio(const CE_RENDERER *r);
const char *ce_render_hw_name(const CE_RENDERER *r);
void ce_render_clear(CE_RENDERER *r, uint16_t rgb565_color);
void ce_render_mark_full_dirty(CE_RENDERER *r);

/* 零除法解码 CEBridge 增量 Tile RLE 直接写入 RGB565 帧缓冲 */
int  ce_render_decode_tile_rle(CE_RENDERER *r, uint16_t tx, uint16_t ty,
                               uint16_t tw, uint16_t th,
                               const uint8_t *rle_data, uint32_t rle_len);

/* 直接拷贝完整 RGB565 帧 */
int  ce_render_blit_raw565(CE_RENDERER *r, uint16_t w, uint16_t h,
                           const uint8_t *pixels, uint32_t len);

/* 解码 H.264 / MJPEG 帧 */
int  ce_render_decode_encoded(CE_RENDERER *r, uint8_t codec_type,
                              const uint8_t *data, uint32_t len);

/* 将 DIBSection BitBlt 到屏幕窗口 DC (1:1 分辨率下自动采用脏矩形局部刷新；若 GPU 激活则直出硬件纹理) */
void ce_render_present(CE_RENDERER *r, HDC dst_dc, int dst_w, int dst_h, int force_full);
void ce_render_present_rect(CE_RENDERER *r, HDC dst_dc, int dst_x, int dst_y, int dst_w, int dst_h, int force_full);
int  ce_render_present_stream_gpu(CE_RENDERER *r, const uint16_t *dock_fb, int dock_w, int dock_h,
                                  int dock_dirty, int win_w, int win_h, int force_full);
int  ce_render_present_buf_gpu(CE_RENDERER *r, const uint16_t *buf_rgb565, int w, int h);

#endif /* MEDIA_RENDER_H */
