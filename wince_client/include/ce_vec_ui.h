#ifndef CE_VEC_UI_H
#define CE_VEC_UI_H

#include "ce_platform.h"

/*
 * 纯 C 定点 SDF 抗锯齿矢量绘图引擎 (直接渲染至 RGB565 帧缓冲)
 *   - 零浮点指令、零动态内存分配、零额外 DLL 导入
 *   - 支持平滑抗锯齿圆角矩形、描边卡片、圆环、胶囊线段、三角形与全套矢量图标
 */

typedef struct _CE_VEC_CANVAS {
    uint16_t *fb;
    int       stride;
    int       w;
    int       h;
} CE_VEC_CANVAS;

static inline uint16_t vec_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint32_t)(r & 0xF8U) << 8) |
                      ((uint32_t)(g & 0xFCU) << 3) |
                      ((uint32_t)b >> 3));
}

void vec_fill_rect(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, uint16_t col);
void vec_round_rect_aa(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, int r, uint16_t col);
void vec_round_card_aa(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, int r,
                       uint16_t fill_col, uint16_t border_col, int border_px);
void vec_circle_aa(CE_VEC_CANVAS *c, int cx, int cy, int r, uint16_t col);
void vec_ring_aa(CE_VEC_CANVAS *c, int cx, int cy, int r_out, int r_in, uint16_t col);
void vec_capsule_aa(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, int half_w_q4, uint16_t col);

/* 抗锯齿矢量图标集 */
void vec_icon_nav(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg);
void vec_icon_music(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg);
void vec_icon_apps(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg);
void vec_icon_back(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg);
void vec_icon_full(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg);
void vec_icon_home_grid(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg);
void vec_icon_home_house(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg);
void vec_icon_power(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg);
void vec_icon_link(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg);
void vec_icon_settings(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg);
void vec_icon_refresh(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg);
void vec_icon_signal_bars(CE_VEC_CANVAS *c, int x0, int y_bot, int bars, uint16_t fg_on, uint16_t fg_off);
void vec_icon_dual_signal_bars(CE_VEC_CANVAS *c, int x0, int y_bot, int bars1, int bars2, uint16_t fg_on, uint16_t fg_off);
void vec_icon_battery(CE_VEC_CANVAS *c, int x0, int y_top, int pct, int charging, uint16_t bg);

#endif /* CE_VEC_UI_H */
