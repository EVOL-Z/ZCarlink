#ifndef MEM_POOL_H
#define MEM_POOL_H

#include "ce_platform.h"

/*
 * 固定静态内存池与环形缓冲区
 * 设计目的: 杜绝 WinCE 6 长期运行下的堆碎片化与 OOM 崩溃
 * 启动时一次性 VirtualAlloc/malloc 分配，运行期间零动态分配
 */

typedef struct _CE_RING_BUF {
    uint8_t         *data;
    uint32_t         capacity;
    volatile uint32_t head;
    volatile uint32_t tail;
    CRITICAL_SECTION lock;
} CE_RING_BUF;

int      ce_ring_init(CE_RING_BUF *rb, uint32_t capacity);
void     ce_ring_destroy(CE_RING_BUF *rb);
void     ce_ring_reset(CE_RING_BUF *rb);
uint32_t ce_ring_readable(const CE_RING_BUF *rb);
uint32_t ce_ring_writable(const CE_RING_BUF *rb);
uint32_t ce_ring_write(CE_RING_BUF *rb, const uint8_t *src, uint32_t len);
uint32_t ce_ring_read(CE_RING_BUF *rb, uint8_t *dst, uint32_t len);
uint32_t ce_ring_peek(const CE_RING_BUF *rb, uint8_t *dst, uint32_t len);
void     ce_ring_skip(CE_RING_BUF *rb, uint32_t len);

/* 全局一次性帧缓冲池 (视频 RX + 控制包) */
typedef struct _CE_FRAME_POOL {
    uint8_t *video_rx_buf;
    uint32_t video_rx_cap;
    uint8_t *ctrl_tx_buf;
    uint32_t ctrl_tx_cap;
    uint8_t *ctrl_rx_buf;
    uint32_t ctrl_rx_cap;
} CE_FRAME_POOL;

int  ce_frame_pool_init(CE_FRAME_POOL *pool, uint32_t video_buf_kb);
void ce_frame_pool_destroy(CE_FRAME_POOL *pool);

#endif /* MEM_POOL_H */
