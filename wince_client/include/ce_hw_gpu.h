/*
 * ce_hw_gpu.h - WinCE 5.0/6.0/7.0 Hardware GPU Renderer (PowerVR / OpenGL ES 1.1 CM)
 * Author: EVOLZ
 * License: MIT
 *
 * Dynamically loads libEGL.dll + libGLES_CM.dll (zero static imports outside COREDLL).
 * Optimized for FLYAUDIO SiRF Prima PowerVR (ddi_powervr.dll / IMGEGL.dll / pvr_kernelm1.dll)
 * and universally compatible with any WinCE 6.0/7.0 OpenGL ES 1.1 GPU.
 * Automatically falls back to GDI BitBlt if EGL/GLES is absent or fails.
 */
#ifndef CE_HW_GPU_H
#define CE_HW_GPU_H

#include "ce_platform.h"

typedef struct _CE_HW_GPU CE_HW_GPU;

/* Create & initialize EGL 1.1 + OpenGL ES 1.1 CM context bound to hwnd (call on UI thread).
 * Returns NULL if hardware GPU is unavailable or initialization fails (safe GDI fallback). */
CE_HW_GPU  *ce_hw_gpu_create(HWND hwnd, int screen_w, int screen_h, int dock_w, int is_flyaudio);
void        ce_hw_gpu_destroy(CE_HW_GPU *gpu);

int         ce_hw_gpu_is_active(const CE_HW_GPU *gpu);
int         ce_hw_gpu_is_flyaudio(const CE_HW_GPU *gpu);
const char *ce_hw_gpu_get_name(const CE_HW_GPU *gpu);

/* Upload dirty horizontal band [dy0..dy1) of an RGB565 frame (stride == fb_w) and swap.
 * Returns 0 on success, < 0 on failure (caller falls back to GDI BitBlt). */
int ce_hw_gpu_present_full(CE_HW_GPU *gpu,
                           const uint16_t *fb_rgb565,
                           int fb_w, int fb_h,
                           int win_w, int win_h,
                           int dy0, int dy1);

/* Streaming composite present: left dock texture (dock_fb) + right video texture (vid_fb)
 * drawn in a single PowerVR hardware eglSwapBuffers call with zero CPU compositing.
 * Returns 0 on success, < 0 on failure (caller falls back to GDI BitBlt). */
int ce_hw_gpu_present_stream(CE_HW_GPU *gpu,
                             const uint16_t *dock_fb, int dock_w, int dock_h, int dock_dirty,
                             const uint16_t *vid_fb, int vid_stride_px, int src_w, int src_h,
                             int vid_dy0, int vid_dy1, int vid_dirty,
                             int win_w, int win_h);

#endif /* CE_HW_GPU_H */
