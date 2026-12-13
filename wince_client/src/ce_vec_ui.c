#include "ce_vec_ui.h"

/* 快速整型平方根 (0 浮点) */
static uint32_t vec_isqrt(uint32_t v) {
    uint32_t res = 0;
    uint32_t bit = 1U << 30;
    while (bit > v) bit >>= 2;
    while (bit != 0) {
        if (v >= res + bit) {
            v -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

/* 5-bit Alpha 混合 RGB565 (a: 0..32) */
static inline uint16_t blend565_a32(uint16_t dst, uint16_t src, uint32_t a) {
    uint32_t d, s, rb, g;
    if (a == 0) return dst;
    if (a >= 32) return src;
    d = dst;
    s = src;
    rb = (((s & 0xF81FU) * a) + ((d & 0xF81FU) * (32U - a))) >> 5;
    g  = (((s & 0x07E0U) * a) + ((d & 0x07E0U) * (32U - a))) >> 5;
    return (uint16_t)((rb & 0xF81FU) | (g & 0x07E0U));
}

static inline void put_px_aa(CE_VEC_CANVAS *c, int x, int y, uint16_t col, uint32_t a32) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || a32 == 0) return;
    {
        uint16_t *p = c->fb + y * c->stride + x;
        *p = blend565_a32(*p, col, a32);
    }
}

void vec_fill_rect(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, uint16_t col) {
    int x, y;
    if (!c || !c->fb) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    if (x0 >= x1 || y0 >= y1) return;
    for (y = y0; y < y1; y++) {
        uint16_t *row = c->fb + y * c->stride;
        for (x = x0; x < x1; x++) row[x] = col;
    }
}

/*
 * SDF 抗锯齿圆角矩形:
 *   - 中间实心部分零分支直接填充，仅 4 个圆角区域做定点距离抗锯齿，ARM11 下极速且完全无毛边
 */
void vec_round_rect_aa(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, int r, uint16_t col) {
    int w, h, y, x;
    int r_q4;
    if (!c || !c->fb || x1 <= x0 || y1 <= y0) return;
    w = x1 - x0;
    h = y1 - y0;
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 1) {
        vec_fill_rect(c, x0, y0, x1, y1, col);
        return;
    }

    /* 中央主矩形 + 左右中段直填 */
    vec_fill_rect(c, x0, y0 + r, x1, y1 - r, col);
    vec_fill_rect(c, x0 + r, y0, x1 - r, y0 + r, col);
    vec_fill_rect(c, x0 + r, y1 - r, x1 - r, y1, col);

    /* 四角抗锯齿 (Q4 定点距离，平滑过渡带宽 1.0px) */
    r_q4 = r << 4;
    for (y = 0; y < r; y++) {
        int dy_q4 = ((r - y) << 4) - 8;
        uint32_t dy2 = (uint32_t)(dy_q4 * dy_q4);
        for (x = 0; x < r; x++) {
            int dx_q4 = ((r - x) << 4) - 8;
            uint32_t dist_q4 = vec_isqrt((uint32_t)(dx_q4 * dx_q4) + dy2);
            int diff = r_q4 - (int)dist_q4; /* +8..+inf => full, -8..+8 => AA */
            if (diff > -8) {
                uint32_t a = (diff >= 8) ? 32U : (uint32_t)((diff + 8) * 2);
                put_px_aa(c, x0 + x,     y0 + y,     col, a);
                put_px_aa(c, x1 - 1 - x, y0 + y,     col, a);
                put_px_aa(c, x0 + x,     y1 - 1 - y, col, a);
                put_px_aa(c, x1 - 1 - x, y1 - 1 - y, col, a);
            }
        }
    }
}

void vec_round_card_aa(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, int r,
                       uint16_t fill_col, uint16_t border_col, int border_px) {
    if (border_px > 0) {
        vec_round_rect_aa(c, x0, y0, x1, y1, r, border_col);
        vec_round_rect_aa(c, x0 + border_px, y0 + border_px,
                          x1 - border_px, y1 - border_px,
                          (r > border_px) ? (r - border_px) : 0, fill_col);
    } else {
        vec_round_rect_aa(c, x0, y0, x1, y1, r, fill_col);
    }
}

void vec_circle_aa(CE_VEC_CANVAS *c, int cx, int cy, int r, uint16_t col) {
    int y, x, r_q4;
    if (!c || !c->fb || r <= 0) return;
    r_q4 = r << 4;
    for (y = -r - 1; y <= r + 1; y++) {
        int dy_q4 = y << 4;
        uint32_t dy2 = (uint32_t)(dy_q4 * dy_q4);
        for (x = -r - 1; x <= r + 1; x++) {
            int dx_q4 = x << 4;
            uint32_t dist_q4 = vec_isqrt((uint32_t)(dx_q4 * dx_q4) + dy2);
            int diff = r_q4 - (int)dist_q4;
            if (diff > -8) {
                uint32_t a = (diff >= 8) ? 32U : (uint32_t)((diff + 8) * 2);
                put_px_aa(c, cx + x, cy + y, col, a);
            }
        }
    }
}

void vec_ring_aa(CE_VEC_CANVAS *c, int cx, int cy, int r_out, int r_in, uint16_t col) {
    int y, x, ro_q4, ri_q4;
    if (!c || !c->fb || r_out <= r_in) return;
    ro_q4 = r_out << 4;
    ri_q4 = r_in << 4;
    for (y = -r_out - 1; y <= r_out + 1; y++) {
        int dy_q4 = y << 4;
        uint32_t dy2 = (uint32_t)(dy_q4 * dy_q4);
        for (x = -r_out - 1; x <= r_out + 1; x++) {
            int dx_q4 = x << 4;
            uint32_t dist_q4 = vec_isqrt((uint32_t)(dx_q4 * dx_q4) + dy2);
            int d_out = ro_q4 - (int)dist_q4;
            int d_in  = (int)dist_q4 - ri_q4;
            int diff  = (d_out < d_in) ? d_out : d_in;
            if (diff > -8) {
                uint32_t a = (diff >= 8) ? 32U : (uint32_t)((diff + 8) * 2);
                put_px_aa(c, cx + x, cy + y, col, a);
            }
        }
    }
}

/* 抗锯齿圆头矢量线段 (SDF 胶囊，half_w_q4 为线宽一半的 Q4 值，如 24 = 1.5px 半径 = 3px 线宽) */
void vec_capsule_aa(CE_VEC_CANVAS *c, int x0, int y0, int x1, int y1, int half_w_q4, uint16_t col) {
    int pad = (half_w_q4 >> 4) + 2;
    int min_x = ((x0 < x1) ? x0 : x1) - pad;
    int max_x = ((x0 > x1) ? x0 : x1) + pad;
    int min_y = ((y0 < y1) ? y0 : y1) - pad;
    int max_y = ((y0 > y1) ? y0 : y1) + pad;
    int vx = (x1 - x0) << 4;
    int vy = (y1 - y0) << 4;
    int64_t len2 = (int64_t)vx * vx + (int64_t)vy * vy;
    int x, y;

    if (!c || !c->fb) return;
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= c->w) max_x = c->w - 1;
    if (max_y >= c->h) max_y = c->h - 1;

    for (y = min_y; y <= max_y; y++) {
        int py = (y - y0) << 4;
        for (x = min_x; x <= max_x; x++) {
            int px = (x - x0) << 4;
            int dx, dy;
            uint32_t dist_q4;
            int diff;
            if (len2 == 0) {
                dx = px; dy = py;
            } else {
                int64_t dot = (int64_t)px * vx + (int64_t)py * vy;
                if (dot <= 0) {
                    dx = px; dy = py;
                } else if (dot >= len2) {
                    dx = px - vx; dy = py - vy;
                } else {
                    /* t_q8 in [0, 256] */
                    int64_t t_q8 = (dot << 8) / len2;
                    dx = px - (int)((vx * t_q8) >> 8);
                    dy = py - (int)((vy * t_q8) >> 8);
                }
            }
            dist_q4 = vec_isqrt((uint32_t)((int64_t)dx * dx + (int64_t)dy * dy));
            diff = half_w_q4 - (int)dist_q4;
            if (diff > -8) {
                uint32_t a = (diff >= 8) ? 32U : (uint32_t)((diff + 8) * 2);
                put_px_aa(c, x, y, col, a);
            }
        }
    }
}

/* ==================== 全抗锯齿矢量图标集 ==================== */

/* 1. 导航纸飞机/箭头矢量图标 */
void vec_icon_nav(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg) {
    vec_capsule_aa(c, cx, cy - 10, cx - 9, cy + 9, 24, fg);
    vec_capsule_aa(c, cx, cy - 10, cx + 9, cy + 9, 24, fg);
    vec_capsule_aa(c, cx - 8, cy + 8, cx, cy + 3, 22, fg);
    vec_capsule_aa(c, cx + 8, cy + 8, cx, cy + 3, 22, fg);
    vec_capsule_aa(c, cx, cy - 5, cx, cy + 2, 26, fg);
}

/* 2. 音符矢量图标 */
void vec_icon_music(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg) {
    vec_capsule_aa(c, cx - 3, cy - 8, cx + 8, cy - 10, 24, fg);
    vec_capsule_aa(c, cx - 3, cy - 7, cx - 3, cy + 6, 20, fg);
    vec_capsule_aa(c, cx + 8, cy - 9, cx + 8, cy + 4, 20, fg);
    vec_circle_aa(c, cx - 6, cy + 7, 4, fg);
    vec_circle_aa(c, cx + 5, cy + 5, 4, fg);
}

/* 3. 2x2 圆角应用矩阵矢量图标 */
void vec_icon_apps(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg) {
    vec_round_rect_aa(c, cx - 10, cy - 10, cx - 2, cy - 2, 3, fg);
    vec_round_rect_aa(c, cx + 2,  cy - 10, cx + 10, cy - 2, 3, fg);
    vec_round_rect_aa(c, cx - 10, cy + 2,  cx - 2, cy + 10, 3, fg);
    vec_round_rect_aa(c, cx + 2,  cy + 2,  cx + 10, cy + 10, 3, fg);
}

/* 4. 极简圆润左返回箭头 */
void vec_icon_back(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg) {
    vec_capsule_aa(c, cx + 4, cy - 9, cx - 5, cy, 24, fg);
    vec_capsule_aa(c, cx - 5, cy, cx + 4, cy + 9, 24, fg);
}

/* 5. 四角全屏展开矢量图标 */
void vec_icon_full(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg) {
    vec_capsule_aa(c, cx - 9, cy - 9, cx - 3, cy - 9, 18, fg);
    vec_capsule_aa(c, cx - 9, cy - 9, cx - 9, cy - 3, 18, fg);
    vec_capsule_aa(c, cx + 3, cy - 9, cx + 9, cy - 9, 18, fg);
    vec_capsule_aa(c, cx + 9, cy - 9, cx + 9, cy - 3, 18, fg);
    vec_capsule_aa(c, cx - 9, cy + 3, cx - 9, cy + 9, 18, fg);
    vec_capsule_aa(c, cx - 9, cy + 9, cx - 3, cy + 9, 18, fg);
    vec_capsule_aa(c, cx + 9, cy + 3, cx + 9, cy + 9, 18, fg);
    vec_capsule_aa(c, cx + 3, cy + 9, cx + 9, cy + 9, 18, fg);
}

/* 6. 3x3 圆点主页矢量图标 */
void vec_icon_home_grid(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg) {
    int r, col;
    for (r = -1; r <= 1; r++) {
        for (col = -1; col <= 1; col++) {
            vec_circle_aa(c, cx + col * 7, cy + r * 7, 2, fg);
        }
    }
}

/* 6b. 现代极简小房子主页矢量图标 */
void vec_icon_home_house(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg) {
    int dy;
    /* 屋顶实心三角填充 */
    for (dy = 0; dy <= 8; dy++) {
        vec_fill_rect(c, cx - dy, cy - 8 + dy, cx + dy + 1, cy - 7 + dy, fg);
    }
    /* 抗锯齿屋檐折线 */
    vec_capsule_aa(c, cx, cy - 10, cx - 10, cy - 1, 22, fg);
    vec_capsule_aa(c, cx, cy - 10, cx + 10, cy - 1, 22, fg);
    /* 房屋主体 */
    vec_round_rect_aa(c, cx - 7, cy - 1, cx + 8, cy + 10, 2, fg);
    /* 居中门洞镂空 */
    vec_round_rect_aa(c, cx - 2, cy + 3, cx + 3, cy + 10, 2, bg);
}

/* 7. 电源退出矢量图标 */
void vec_icon_power(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg) {
    vec_ring_aa(c, cx, cy + 2, 9, 6, fg);
    vec_fill_rect(c, cx - 4, cy - 9, cx + 5, cy, bg);
    vec_capsule_aa(c, cx, cy - 10, cx, cy, 22, fg);
}

/* 8. 互联双环矢量图标 */
void vec_icon_link(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg) {
    (void)bg;
    vec_ring_aa(c, cx - 4, cy, 7, 4, fg);
    vec_ring_aa(c, cx + 4, cy, 7, 4, fg);
}

/* 9. 现代滑块设置矢量图标 */
void vec_icon_settings(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg) {
    vec_capsule_aa(c, cx - 10, cy - 7, cx + 10, cy - 7, 16, fg);
    vec_circle_aa(c, cx - 4, cy - 7, 3, fg);
    vec_capsule_aa(c, cx - 10, cy, cx + 10, cy, 16, fg);
    vec_circle_aa(c, cx + 4, cy, 3, fg);
    vec_capsule_aa(c, cx - 10, cy + 7, cx + 10, cy + 7, 16, fg);
    vec_circle_aa(c, cx - 2, cy + 7, 3, fg);
}

/* 10. 极简刷新同步矢量图标 */
void vec_icon_refresh(CE_VEC_CANVAS *c, int cx, int cy, uint16_t fg, uint16_t bg) {
    vec_ring_aa(c, cx, cy, 9, 6, fg);
    vec_fill_rect(c, cx + 2, cy - 10, cx + 11, cy - 1, bg);
    vec_capsule_aa(c, cx + 3, cy - 8, cx + 9, cy - 4, 18, fg);
    vec_capsule_aa(c, cx + 8, cy - 10, cx + 9, cy - 4, 18, fg);
}

/* 11. 类 CarPlay 4 格递增圆头手机信号矢量图标 (总宽 18px, 总高 12px) */
void vec_icon_signal_bars(CE_VEC_CANVAS *c, int x0, int y_bot, int bars, uint16_t fg_on, uint16_t fg_off) {
    static const int bar_h[4] = { 4, 6, 9, 12 };
    int i;
    if (bars < 0) bars = 0;
    if (bars > 4) bars = 4;
    for (i = 0; i < 4; i++) {
        int bx = x0 + i * 5;
        int bh = bar_h[i];
        int yt = y_bot - bh;
        uint16_t col = (i < bars) ? fg_on : fg_off;
        /* 上下 1px 圆头抗锯齿 + 中段实心，还原精致 CarPlay 胶囊信号柱 */
        put_px_aa(c, bx,     yt, col, 16);
        put_px_aa(c, bx + 1, yt, col, 32);
        put_px_aa(c, bx + 2, yt, col, 16);
        if (bh > 2) {
            vec_fill_rect(c, bx, yt + 1, bx + 3, y_bot - 1, col);
        }
        put_px_aa(c, bx,     y_bot - 1, col, 16);
        put_px_aa(c, bx + 1, y_bot - 1, col, 32);
        put_px_aa(c, bx + 2, y_bot - 1, col, 16);
    }
}

/* 11b. 类 CarPlay / 双卡叠层手机信号矢量图标 (总宽 18px, 总高 13px: 上排 SIM1 4格递增柱 + 下排 SIM2 4格圆点柱) */
void vec_icon_dual_signal_bars(CE_VEC_CANVAS *c, int x0, int y_bot, int bars1, int bars2, uint16_t fg_on, uint16_t fg_off) {
    static const int bar1_h[4] = { 3, 4, 6, 8 };
    int i;
    int y_mid = y_bot - 5; /* 下排 SIM2 占 [y_bot-3, y_bot)，中间留 2px 清晰分隔槽 */
    if (bars1 < 0) bars1 = 0;
    if (bars1 > 4) bars1 = 4;
    if (bars2 < 0) bars2 = 0;
    if (bars2 > 4) bars2 = 4;
    for (i = 0; i < 4; i++) {
        int bx = x0 + i * 5;
        int bh = bar1_h[i];
        int yt = y_mid - bh;
        uint16_t col1 = (i < bars1) ? fg_on : fg_off;
        uint16_t col2 = (i < bars2) ? fg_on : fg_off;
        /* 上排: SIM1 递增胶囊柱 */
        put_px_aa(c, bx,     yt, col1, 16);
        put_px_aa(c, bx + 1, yt, col1, 32);
        put_px_aa(c, bx + 2, yt, col1, 16);
        if (bh > 2) {
            vec_fill_rect(c, bx, yt + 1, bx + 3, y_mid - 1, col1);
        }
        put_px_aa(c, bx,     y_mid - 1, col1, 16);
        put_px_aa(c, bx + 1, y_mid - 1, col1, 32);
        put_px_aa(c, bx + 2, y_mid - 1, col1, 16);
        /* 下排: SIM2 3x3 圆润点阵信号柱 */
        put_px_aa(c, bx,     y_bot - 3, col2, 18);
        put_px_aa(c, bx + 1, y_bot - 3, col2, 32);
        put_px_aa(c, bx + 2, y_bot - 3, col2, 18);
        vec_fill_rect(c, bx, y_bot - 2, bx + 3, y_bot - 1, col2);
        put_px_aa(c, bx,     y_bot - 1, col2, 18);
        put_px_aa(c, bx + 1, y_bot - 1, col2, 32);
        put_px_aa(c, bx + 2, y_bot - 1, col2, 18);
    }
}

/* 12. 类 CarPlay 圆润电池胶囊矢量图标 (总宽 24px, 总高 12px；pct<0 为待机暗框，支持充电绿+闪电/低电红/高对比白) */
void vec_icon_battery(CE_VEC_CANVAS *c, int x0, int y_top, int pct, int charging, uint16_t bg) {
    uint16_t c_border;
    uint16_t c_fill;
    int body_w = 22;
    int body_h = 12;
    int fill_max = body_w - 4;
    int fill_w = 0;
    int connected = (pct >= 0);

    if (pct > 100) pct = 100;

    if (!connected) {
        c_border = vec_rgb(71, 85, 105);   /* 未连接暗灰外框 */
        c_fill   = bg;
    } else if (charging) {
        c_border = vec_rgb(134, 239, 172); /* 充电淡绿高亮框 */
        c_fill   = vec_rgb(34, 197, 94);   /* CarPlay 充电亮绿 */
    } else if (pct <= 20) {
        c_border = vec_rgb(252, 165, 165); /* 低电警示浅红框 */
        c_fill   = vec_rgb(239, 68, 68);   /* 低电量警示红 */
    } else {
        c_border = vec_rgb(203, 213, 225); /* 常规浅银描边 */
        c_fill   = vec_rgb(248, 250, 252); /* 常规状态高对比纯白 */
    }

    /* 外框圆角胶囊 + 右侧圆润正极小凸起 */
    vec_round_card_aa(c, x0, y_top, x0 + body_w, y_top + body_h, 3, bg, c_border, 1);
    vec_fill_rect(c, x0 + body_w, y_top + 3, x0 + body_w + 1, y_top + body_h - 3, c_border);
    put_px_aa(c, x0 + body_w + 1, y_top + 3, c_border, 18);
    vec_fill_rect(c, x0 + body_w + 1, y_top + 4, x0 + body_w + 2, y_top + body_h - 4, c_border);
    put_px_aa(c, x0 + body_w + 1, y_top + body_h - 4, c_border, 18);

    /* 内部按百分比比例填充 */
    if (connected && pct > 0) {
        fill_w = (fill_max * pct + 50) / 100;
        if (fill_w < 2) fill_w = 2;
        if (fill_w > fill_max) fill_w = fill_max;
        vec_round_rect_aa(c, x0 + 2, y_top + 2, x0 + 2 + fill_w, y_top + body_h - 2,
                          (fill_w >= 5) ? 2 : 1, c_fill);
    }

    /* 充电时在电池中部叠绘高对比闪电标识 (暗边衬底 + 纯白闪电) */
    if (connected && charging) {
        int mx = x0 + (body_w / 2);
        int my = y_top + (body_h / 2);
        uint16_t halo = vec_rgb(10, 36, 20);
        uint16_t bolt = vec_rgb(255, 255, 255);
        vec_capsule_aa(c, mx + 1, my - 4, mx - 2, my,     18, halo);
        vec_capsule_aa(c, mx - 2, my,     mx + 2, my,     18, halo);
        vec_capsule_aa(c, mx + 2, my,     mx - 1, my + 4, 18, halo);
        vec_capsule_aa(c, mx + 1, my - 4, mx - 2, my,     10, bolt);
        vec_capsule_aa(c, mx - 2, my,     mx + 2, my,     10, bolt);
        vec_capsule_aa(c, mx + 2, my,     mx - 1, my + 4, 10, bolt);
    }
}
