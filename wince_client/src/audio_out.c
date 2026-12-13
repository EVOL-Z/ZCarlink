#include "audio_out.h"

/*
 * 动态解析 waveOut API (防止精简版 WinCE 6 GPS ROM 缺少音频导出导致程序无法启动)
 */
typedef MMRESULT (WINAPI *PFN_waveOutOpen)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
typedef MMRESULT (WINAPI *PFN_waveOutClose)(HWAVEOUT);
typedef MMRESULT (WINAPI *PFN_waveOutPrepareHeader)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *PFN_waveOutUnprepareHeader)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *PFN_waveOutWrite)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *PFN_waveOutReset)(HWAVEOUT);

static PFN_waveOutOpen            p_waveOutOpen = NULL;
static PFN_waveOutClose           p_waveOutClose = NULL;
static PFN_waveOutPrepareHeader   p_waveOutPrepareHeader = NULL;
static PFN_waveOutUnprepareHeader p_waveOutUnprepareHeader = NULL;
static PFN_waveOutWrite           p_waveOutWrite = NULL;
static PFN_waveOutReset           p_waveOutReset = NULL;
static int                        g_wave_resolved = 0;

static int resolve_wave_apis(void) {
    HMODULE h;
    if (g_wave_resolved) return (p_waveOutOpen != NULL) ? 0 : -1;
    g_wave_resolved = 1;
#ifdef _WIN32_WCE
    h = LoadLibraryW(L"coredll.dll");
    if (!h) return -1;
    p_waveOutOpen            = (PFN_waveOutOpen)GetProcAddressW(h, L"waveOutOpen");
    p_waveOutClose           = (PFN_waveOutClose)GetProcAddressW(h, L"waveOutClose");
    p_waveOutPrepareHeader   = (PFN_waveOutPrepareHeader)GetProcAddressW(h, L"waveOutPrepareHeader");
    p_waveOutUnprepareHeader = (PFN_waveOutUnprepareHeader)GetProcAddressW(h, L"waveOutUnprepareHeader");
    p_waveOutWrite           = (PFN_waveOutWrite)GetProcAddressW(h, L"waveOutWrite");
    p_waveOutReset           = (PFN_waveOutReset)GetProcAddressW(h, L"waveOutReset");
#else
    h = LoadLibraryW(L"winmm.dll");
    if (!h) return -1;
    p_waveOutOpen            = (PFN_waveOutOpen)GetProcAddress(h, "waveOutOpen");
    p_waveOutClose           = (PFN_waveOutClose)GetProcAddress(h, "waveOutClose");
    p_waveOutPrepareHeader   = (PFN_waveOutPrepareHeader)GetProcAddress(h, "waveOutPrepareHeader");
    p_waveOutUnprepareHeader = (PFN_waveOutUnprepareHeader)GetProcAddress(h, "waveOutUnprepareHeader");
    p_waveOutWrite           = (PFN_waveOutWrite)GetProcAddress(h, "waveOutWrite");
    p_waveOutReset           = (PFN_waveOutReset)GetProcAddress(h, "waveOutReset");
#endif
    if (!p_waveOutOpen || !p_waveOutClose || !p_waveOutPrepareHeader ||
        !p_waveOutUnprepareHeader || !p_waveOutWrite || !p_waveOutReset) {
        p_waveOutOpen = NULL;
        return -1;
    }
    return 0;
}

int ce_audio_init(CE_AUDIO_OUT *a, uint32_t sample_rate, uint16_t channels,
                  uint16_t bits, int num_bufs) {
    WAVEFORMATEX wfx;
    MMRESULT mm;
    int i;

    if (!a || resolve_wave_apis() != 0) return -1;
    memset(a, 0, sizeof(*a));
    InitializeCriticalSection(&a->lock);

    if (num_bufs < 2) num_bufs = 2;
    if (num_bufs > CE_MAX_AUDIO_BUFFERS) num_bufs = CE_MAX_AUDIO_BUFFERS;

    a->sample_rate = sample_rate;
    a->channels    = channels;
    a->bits        = bits;
    a->num_bufs    = num_bufs;

    memset(&wfx, 0, sizeof(wfx));
    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = channels;
    wfx.nSamplesPerSec  = sample_rate;
    wfx.wBitsPerSample  = bits;
    wfx.nBlockAlign     = (WORD)((channels * bits) / 8);
    wfx.nAvgBytesPerSec = sample_rate * wfx.nBlockAlign;

    mm = p_waveOutOpen(&a->h_wave, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (mm != MMSYSERR_NOERROR) {
        DeleteCriticalSection(&a->lock);
        return -1;
    }
    a->is_open = 1;

    for (i = 0; i < num_bufs; i++) {
        a->bufs[i] = (uint8_t *)VirtualAlloc(NULL, CE_AUDIO_CHUNK_BYTES,
                                             MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!a->bufs[i]) {
            ce_audio_destroy(a);
            return -1;
        }
        memset(&a->hdrs[i], 0, sizeof(WAVEHDR));
        a->hdrs[i].lpData         = (LPSTR)a->bufs[i];
        a->hdrs[i].dwBufferLength = CE_AUDIO_CHUNK_BYTES;
        p_waveOutPrepareHeader(a->h_wave, &a->hdrs[i], sizeof(WAVEHDR));
        a->hdrs[i].dwFlags |= WHDR_DONE;
    }

    return 0;
}

void ce_audio_destroy(CE_AUDIO_OUT *a) {
    int i;
    if (!a || !a->is_open) return;
    EnterCriticalSection(&a->lock);
    if (a->h_wave && p_waveOutReset && p_waveOutUnprepareHeader && p_waveOutClose) {
        p_waveOutReset(a->h_wave);
        for (i = 0; i < a->num_bufs; i++) {
            if (a->bufs[i]) {
                p_waveOutUnprepareHeader(a->h_wave, &a->hdrs[i], sizeof(WAVEHDR));
                VirtualFree(a->bufs[i], 0, MEM_RELEASE);
                a->bufs[i] = NULL;
            }
        }
        p_waveOutClose(a->h_wave);
        a->h_wave = NULL;
    }
    a->is_open = 0;
    LeaveCriticalSection(&a->lock);
    DeleteCriticalSection(&a->lock);
}

int ce_audio_write_pcm(CE_AUDIO_OUT *a, const uint8_t *pcm, uint32_t len) {
    int tries, idx;
    uint32_t chunk;
    if (!a || !a->is_open || !pcm || len == 0 || !p_waveOutWrite) return -1;

    EnterCriticalSection(&a->lock);
    idx = -1;
    for (tries = 0; tries < a->num_bufs; tries++) {
        int cand = (a->next_idx + tries) % a->num_bufs;
        if (a->hdrs[cand].dwFlags & WHDR_DONE) {
            idx = cand;
            break;
        }
    }

    if (idx >= 0) {
        chunk = (len > CE_AUDIO_CHUNK_BYTES) ? CE_AUDIO_CHUNK_BYTES : len;
        memcpy(a->bufs[idx], pcm, chunk);
        a->hdrs[idx].dwBufferLength = chunk;
        a->hdrs[idx].dwFlags &= ~WHDR_DONE;
        p_waveOutWrite(a->h_wave, &a->hdrs[idx], sizeof(WAVEHDR));
        a->next_idx = (idx + 1) % a->num_bufs;
    }
    LeaveCriticalSection(&a->lock);
    return (idx >= 0) ? 0 : 1;
}
