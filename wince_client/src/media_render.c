#include "media_render.h"
#include "ce_jpeg.h"

/*
 * RGB565 DIBSection 定义 (带 3 个 DWORD 色彩掩码)
 */
typedef struct _BITMAPINFO_RGB565 {
    BITMAPINFOHEADER bmiHeader;
    DWORD            bmiColors[3];
} BITMAPINFO_RGB565;

static void expand_dirty_locked(CE_RENDERER *r, int x0, int y0, int x1, int y1) {
    if (!r->has_dirty) {
        r->dirty_x0  = x0;
        r->dirty_y0  = y0;
        r->dirty_x1  = x1;
        r->dirty_y1  = y1;
        r->has_dirty = 1;
    } else {
        if (x0 < r->dirty_x0) r->dirty_x0 = x0;
        if (y0 < r->dirty_y0) r->dirty_y0 = y0;
        if (x1 > r->dirty_x1) r->dirty_x1 = x1;
        if (y1 > r->dirty_y1) r->dirty_y1 = y1;
    }
}

int ce_render_init(CE_RENDERER *r, HWND hwnd, int width, int height) {
    return ce_render_init_ex(r, hwnd, width, height, 1);
}

int ce_render_init_ex(CE_RENDERER *r, HWND hwnd, int width, int height, int enable_hw_decode) {
    HDC wnd_dc;
    BITMAPINFO_RGB565 bmi;
    void *bits = NULL;

    if (!r || width <= 0 || height <= 0) return -1;
    memset(r, 0, sizeof(*r));
    r->width     = width;
    r->height    = height;
    {
        int dw = ce_calc_stream_dock_w(width);
        r->content_w = (width > dw) ? (width - dw) : width;
    }
    r->content_h = height;
    InitializeCriticalSection(&r->fb_lock);

    wnd_dc = GetDC(hwnd);
    r->mem_dc = CreateCompatibleDC(wnd_dc);
    ReleaseDC(hwnd, wnd_dc);
    if (!r->mem_dc) {
        DeleteCriticalSection(&r->fb_lock);
        return -1;
    }

    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = width;
    bmi.bmiHeader.biHeight      = -height;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 16;
    bmi.bmiHeader.biCompression = BI_BITFIELDS;
    bmi.bmiColors[0]            = 0xF800; /* Red   5-bit */
    bmi.bmiColors[1]            = 0x07E0; /* Green 6-bit */
    bmi.bmiColors[2]            = 0x001F; /* Blue  5-bit */

    r->dib_bmp = CreateDIBSection(r->mem_dc, (const BITMAPINFO *)&bmi,
                                  DIB_RGB_COLORS, &bits, NULL, 0);
    if (!r->dib_bmp || !bits) {
        DeleteDC(r->mem_dc);
        r->mem_dc = NULL;
        DeleteCriticalSection(&r->fb_lock);
        return -1;
    }

    r->old_bmp   = (HBITMAP)SelectObject(r->mem_dc, r->dib_bmp);
    r->fb_rgb565 = (uint16_t *)bits;
    ce_render_clear(r, 0x0841);

    /* 初始化通用多级硬件视频解码引擎 (飞歌专属极速档 / 非飞歌通用 Plugin+DMO+DirectShow H.264) */
    r->hw_codec = ce_hw_codec_create(enable_hw_decode, width, height);

    /* 注: 2006 PowerVR MBXLite (EGL 1.1 / libpvrWCEWSEGL.dll) 窗口纹理存在硬件花屏缺陷，
     * 2D 投屏直出统一采用原生 16-bit RGB565 DIBSection + ddi_powervr.dll 硬件 2D BitBlt (零花屏、零扭曲、像素点对点清晰)。 */
    r->hw_gpu = NULL;

    return 0;
}

int ce_render_has_hw_h264(const CE_RENDERER *r) {
    return (r && r->hw_codec) ? ce_hw_codec_has_h264(r->hw_codec) : 0;
}

int ce_render_has_hw_gpu(const CE_RENDERER *r) {
    return (r && r->hw_gpu) ? ce_hw_gpu_is_active(r->hw_gpu) : 0;
}

int ce_render_is_flyaudio(const CE_RENDERER *r) {
    return (r && r->hw_codec) ? ce_hw_codec_is_flyaudio(r->hw_codec) : 0;
}

const char *ce_render_hw_name(const CE_RENDERER *r) {
    return (r && r->hw_codec) ? ce_hw_codec_get_name(r->hw_codec) : "SW ARMv4I";
}

void ce_render_destroy(CE_RENDERER *r) {
    if (!r) return;
    EnterCriticalSection(&r->fb_lock);
    if (r->hw_gpu) {
        ce_hw_gpu_destroy(r->hw_gpu);
        r->hw_gpu = NULL;
    }
    if (r->hw_codec) {
        ce_hw_codec_destroy(r->hw_codec);
        r->hw_codec = NULL;
    }
    if (r->mem_dc) {
        if (r->old_bmp) SelectObject(r->mem_dc, r->old_bmp);
        if (r->dib_bmp) DeleteObject(r->dib_bmp);
        DeleteDC(r->mem_dc);
        r->mem_dc    = NULL;
        r->dib_bmp   = NULL;
        r->old_bmp   = NULL;
        r->fb_rgb565 = NULL;
    }
    LeaveCriticalSection(&r->fb_lock);
    DeleteCriticalSection(&r->fb_lock);
}

void ce_render_clear(CE_RENDERER *r, uint16_t rgb565_color) {
    uint32_t pair;
    uint32_t *dst32;
    int total_pairs, i;

    if (!r || !r->fb_rgb565) return;
    EnterCriticalSection(&r->fb_lock);
    /* 每次 32-bit 写两个像素，在 ARMv4I 上填充速度翻倍 */
    pair = ((uint32_t)rgb565_color << 16) | (uint32_t)rgb565_color;
    dst32 = (uint32_t *)r->fb_rgb565;
    total_pairs = (r->width * r->height) >> 1;
    for (i = 0; i < total_pairs; i++) {
        dst32[i] = pair;
    }
    if ((r->width * r->height) & 1) {
        r->fb_rgb565[r->width * r->height - 1] = rgb565_color;
    }
    expand_dirty_locked(r, 0, 0, r->width, r->height);
    LeaveCriticalSection(&r->fb_lock);
}

void ce_render_mark_full_dirty(CE_RENDERER *r) {
    if (!r) return;
    EnterCriticalSection(&r->fb_lock);
    expand_dirty_locked(r, 0, 0, r->width, r->height);
    LeaveCriticalSection(&r->fb_lock);
}

/*
 * ARMv4I 极致优化版 RGB565 Tile-RLE 解码器:
 *   - 彻底消除内层循环中的除法 `/` 与取模 `%` (ARMv4 无硬件除法器)
 *   - 使用行指针 + 剩余行宽批量填充/拷贝，吞吐提升 5~10 倍
 */
int ce_render_decode_tile_rle(CE_RENDERER *r, uint16_t tx, uint16_t ty,
                              uint16_t tw, uint16_t th,
                              const uint8_t *rle_data, uint32_t rle_len) {
    uint32_t pos = 0;
    uint32_t lx = 0, ly = 0;
    uint16_t *dst_row;
    int stride;
    uint16_t clip_w, clip_h;

    if (!r || !r->fb_rgb565 || !rle_data || tw == 0 || th == 0) return -1;
    if (tx >= (uint16_t)r->width || ty >= (uint16_t)r->height) return -1;

    clip_w = (tx + tw > (uint16_t)r->width)  ? (uint16_t)(r->width - tx)  : tw;
    clip_h = (ty + th > (uint16_t)r->height) ? (uint16_t)(r->height - ty) : th;
    stride = r->width;

    EnterCriticalSection(&r->fb_lock);
    dst_row = r->fb_rgb565 + (uint32_t)ty * (uint32_t)stride + (uint32_t)tx;

    while (pos < rle_len && ly < th) {
        uint8_t ctrl = rle_data[pos++];
        if (ctrl & 0x80) {
            uint32_t count = (uint32_t)(ctrl & 0x7F) + 1;
            uint16_t color;
            if (pos + 2 > rle_len) break;
            color = (uint16_t)((uint16_t)rle_data[pos] | ((uint16_t)rle_data[pos + 1] << 8));
            pos += 2;

            while (count > 0 && ly < th) {
                uint32_t row_rem = (uint32_t)tw - lx;
                uint32_t step = (count < row_rem) ? count : row_rem;
                if (ly < clip_h && lx < clip_w) {
                    uint32_t draw_end = lx + step;
                    uint16_t *p;
                    uint32_t rem;
                    if (draw_end > clip_w) draw_end = clip_w;
                    p = dst_row + lx;
                    rem = draw_end - lx;
                    if (rem >= 4) {
                        uint32_t pair = ((uint32_t)color << 16) | (uint32_t)color;
                        if (((uintptr_t)p) & 2U) {
                            *p++ = color;
                            rem--;
                        }
                        {
                            uint32_t *p32 = (uint32_t *)p;
                            uint32_t n32 = rem >> 1;
                            while (n32 >= 4) {
                                p32[0] = pair; p32[1] = pair; p32[2] = pair; p32[3] = pair;
                                p32 += 4;
                                n32 -= 4;
                            }
                            while (n32--) *p32++ = pair;
                            p = (uint16_t *)p32;
                            if (rem & 1U) *p = color;
                        }
                    } else {
                        while (rem--) *p++ = color;
                    }
                }
                lx += step;
                count -= step;
                if (lx == tw) {
                    lx = 0;
                    ly++;
                    dst_row += stride;
                }
            }
        } else {
            uint32_t count = (uint32_t)ctrl + 1;
            if (pos + (count << 1) > rle_len) break;

            while (count > 0 && ly < th) {
                uint32_t row_rem = (uint32_t)tw - lx;
                uint32_t step = (count < row_rem) ? count : row_rem;
                if (ly < clip_h && lx < clip_w) {
                    uint32_t draw_n = step;
                    if (lx + draw_n > clip_w) draw_n = clip_w - lx;
                    /* ARMv4I 小端下源数据即标准 LE RGB565，直接整段 memcpy 零逐字节拼装 */
                    memcpy(dst_row + lx, rle_data + pos, draw_n << 1);
                }
                pos += (step << 1);
                lx += step;
                count -= step;
                if (lx == tw) {
                    lx = 0;
                    ly++;
                    dst_row += stride;
                }
            }
        }
    }

    expand_dirty_locked(r, tx, ty, tx + clip_w, ty + clip_h);
    LeaveCriticalSection(&r->fb_lock);
    return 0;
}

int ce_render_blit_raw565(CE_RENDERER *r, uint16_t w, uint16_t h,
                          const uint8_t *pixels, uint32_t len) {
    uint32_t copy_w, copy_h, y;
    if (!r || !r->fb_rgb565 || !pixels) return -1;
    copy_w = (w < (uint16_t)r->width)  ? w : (uint16_t)r->width;
    copy_h = (h < (uint16_t)r->height) ? h : (uint16_t)r->height;
    if (len < (uint32_t)w * (uint32_t)h * 2) return -1;

    EnterCriticalSection(&r->fb_lock);
    for (y = 0; y < copy_h; y++) {
        memcpy(r->fb_rgb565 + y * r->width, pixels + y * w * 2, copy_w * 2);
    }
    expand_dirty_locked(r, 0, 0, (int)copy_w, (int)copy_h);
    LeaveCriticalSection(&r->fb_lock);
    return 0;
}

int ce_render_decode_encoded(CE_RENDERER *r, uint8_t codec_type,
                             const uint8_t *data, uint32_t len) {
    int ret = -1;
    int dw = 0, dh = 0;
    if (!r || !r->fb_rgb565 || !data || len == 0) return -1;

    /* 1. 优先尝试通用硬件解码引擎 (H.264: Plugin/DMO/DShow; MJPEG: Plugin 硬件加速) */
    if (r->hw_codec &&
        ((codec_type == CE_CODEC_H264 && ce_hw_codec_has_h264(r->hw_codec)) ||
         (codec_type == CE_CODEC_MJPEG && ce_hw_codec_has_mjpeg(r->hw_codec)))) {
        EnterCriticalSection(&r->fb_lock);
        ret = ce_hw_codec_decode_rgb565(r->hw_codec, codec_type, data, len,
                                        r->fb_rgb565, r->width, r->width, r->height, &dw, &dh);
        if (ret == 0 && dw > 0 && dh > 0) {
            r->content_w = (dw <= r->width)  ? dw : r->width;
            r->content_h = (dh <= r->height) ? dh : r->height;
            expand_dirty_locked(r, 0, 0, r->content_w, r->content_h);
        }
        LeaveCriticalSection(&r->fb_lock);
        if (ret == 0 || codec_type == CE_CODEC_H264) return ret;
    }

    /* 2. 内置纯整型 ARMv4I Baseline JPEG -> RGB565 高速回退解码器 */
    if (codec_type == CE_CODEC_MJPEG) {
        EnterCriticalSection(&r->fb_lock);
        ret = ce_jpeg_decode_rgb565(data, len, r->fb_rgb565, r->width, r->width, r->height, &dw, &dh);
        if (ret == 0 && dw > 0 && dh > 0) {
            r->content_w = (dw <= r->width)  ? dw : r->width;
            r->content_h = (dh <= r->height) ? dh : r->height;
            expand_dirty_locked(r, 0, 0, r->content_w, r->content_h);
        }
        LeaveCriticalSection(&r->fb_lock);
        return ret;
    }
    return ret;
}

void ce_render_present_rect(CE_RENDERER *r, HDC dst_dc, int dst_x, int dst_y,
                            int dst_w, int dst_h, int force_full) {
    int src_w, src_h;
    if (!r || !r->mem_dc || !dst_dc || dst_w <= 0 || dst_h <= 0) return;
    EnterCriticalSection(&r->fb_lock);
    src_w = (r->content_w > 0 && r->content_w <= r->width)  ? r->content_w : r->width;
    src_h = (r->content_h > 0 && r->content_h <= r->height) ? r->content_h : r->height;

    if (dst_w == src_w && dst_h == src_h) {
        /* 1:1 像素直拷 BitBlt (零 StretchBlt 彻底消除 SiRF 驱动黑屏闪烁，文字清晰且极快) */
        if (!force_full && r->has_dirty) {
            int dx = r->dirty_x0;
            int dy = r->dirty_y0;
            int dw = ((r->dirty_x1 > src_w) ? src_w : r->dirty_x1) - dx;
            int dh = ((r->dirty_y1 > src_h) ? src_h : r->dirty_y1) - dy;
            if (dw > 0 && dh > 0) {
                BitBlt(dst_dc, dst_x + dx, dst_y + dy, dw, dh, r->mem_dc, dx, dy, SRCCOPY);
            }
        } else {
            BitBlt(dst_dc, dst_x, dst_y, src_w, src_h, r->mem_dc, 0, 0, SRCCOPY);
        }
    } else {
        /* 仅在全屏/停靠栏切换尺寸不匹配时整帧 StretchBlt (严禁带非零 src_y 的局部 StretchBlt!) */
        StretchBlt(dst_dc, dst_x, dst_y, dst_w, dst_h, r->mem_dc, 0, 0, src_w, src_h, SRCCOPY);
    }
    r->has_dirty = 0;
    LeaveCriticalSection(&r->fb_lock);
}

void ce_render_present(CE_RENDERER *r, HDC dst_dc, int dst_w, int dst_h, int force_full) {
    /* 待机与设置页始终按完整缓冲 width x height (800x480) 1:1 直出，严禁按投屏区 content_w(736) 裁切或拉伸! */
    (void)force_full;
    if (!r || !r->mem_dc || dst_w <= 0 || dst_h <= 0) return;
    EnterCriticalSection(&r->fb_lock);
    if (r->hw_gpu && ce_hw_gpu_is_active(r->hw_gpu) && r->fb_rgb565) {
        if (ce_hw_gpu_present_full(r->hw_gpu, r->fb_rgb565, r->width, r->height,
                                   dst_w, dst_h, 0, r->height) == 0) {
            r->has_dirty = 0;
            LeaveCriticalSection(&r->fb_lock);
            return;
        }
    }
    if (dst_dc) {
        if (dst_w == r->width && dst_h == r->height) {
            BitBlt(dst_dc, 0, 0, dst_w, dst_h, r->mem_dc, 0, 0, SRCCOPY);
        } else {
            StretchBlt(dst_dc, 0, 0, dst_w, dst_h, r->mem_dc, 0, 0, r->width, r->height, SRCCOPY);
        }
    }
    r->has_dirty = 0;
    LeaveCriticalSection(&r->fb_lock);
}

int ce_render_present_stream_gpu(CE_RENDERER *r, const uint16_t *dock_fb, int dock_w, int dock_h,
                                 int dock_dirty, int win_w, int win_h, int force_full) {
    int src_w, src_h, dy0, dy1, vid_dirty, ret;
    if (!r || !r->hw_gpu || !ce_hw_gpu_is_active(r->hw_gpu) || !r->fb_rgb565) return -1;
    EnterCriticalSection(&r->fb_lock);
    src_w = (r->content_w > 0 && r->content_w <= r->width)  ? r->content_w : r->width;
    src_h = (r->content_h > 0 && r->content_h <= r->height) ? r->content_h : r->height;
    vid_dirty = force_full || r->has_dirty;
    if (!force_full && r->has_dirty) {
        dy0 = r->dirty_y0;
        dy1 = (r->dirty_y1 > src_h) ? src_h : r->dirty_y1;
    } else {
        dy0 = 0;
        dy1 = src_h;
    }
    ret = ce_hw_gpu_present_stream(r->hw_gpu, dock_fb, dock_w, dock_h, dock_dirty,
                                   r->fb_rgb565, r->width, src_w, src_h,
                                   dy0, dy1, vid_dirty, win_w, win_h);
    if (ret == 0) r->has_dirty = 0;
    LeaveCriticalSection(&r->fb_lock);
    return ret;
}

int ce_render_present_buf_gpu(CE_RENDERER *r, const uint16_t *buf_rgb565, int w, int h) {
    if (!r || !r->hw_gpu || !ce_hw_gpu_is_active(r->hw_gpu) || !buf_rgb565) return -1;
    return ce_hw_gpu_present_full(r->hw_gpu, buf_rgb565, w, h, w, h, 0, h);
}
