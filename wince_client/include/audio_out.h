#ifndef AUDIO_OUT_H
#define AUDIO_OUT_H

#include "ce_platform.h"

/*
 * WinCE 6 waveOut 固定缓冲低延迟 PCM 播放器
 * 内存占用: 4 * 8KB = 32KB (零运行时动态分配)
 */

typedef struct _CE_AUDIO_OUT {
    HWAVEOUT         h_wave;
    WAVEHDR          hdrs[CE_MAX_AUDIO_BUFFERS];
    uint8_t         *bufs[CE_MAX_AUDIO_BUFFERS];
    int              num_bufs;
    int              next_idx;
    uint32_t         sample_rate;
    uint16_t         channels;
    uint16_t         bits;
    int              is_open;
    CRITICAL_SECTION lock;
} CE_AUDIO_OUT;

int  ce_audio_init(CE_AUDIO_OUT *a, uint32_t sample_rate, uint16_t channels,
                   uint16_t bits, int num_bufs);
void ce_audio_destroy(CE_AUDIO_OUT *a);
int  ce_audio_write_pcm(CE_AUDIO_OUT *a, const uint8_t *pcm, uint32_t len);

#endif /* AUDIO_OUT_H */
