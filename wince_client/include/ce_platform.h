#ifndef CE_PLATFORM_H
#define CE_PLATFORM_H

/*
 * ZCarlink - WinCE 6.0 (ARMv4I) & Win32 统一平台抽象层
 * 目标: 兼容 Visual Studio 2008 (ARMV4I), CeGCC (arm-mingw32ce-gcc),
 *       以及桌面 Windows (用于 PC 端联调与单元测试)
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winsock2.h>
#include <mmsystem.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* 固定宽度整数类型 (兼容 VS2008 无 stdint.h 的情况) */
#if defined(_MSC_VER) && (_MSC_VER < 1600)
typedef signed char        int8_t;
typedef unsigned char      uint8_t;
typedef signed short       int16_t;
typedef unsigned short     uint16_t;
typedef signed int         int32_t;
typedef unsigned int       uint32_t;
typedef signed __int64     int64_t;
typedef unsigned __int64   uint64_t;
#else
#include <stdint.h>
#endif

/* WinCE 6 蓝牙 RFCOMM 结构体 (与 WinCE 6 ws2bth.h SOCKADDR_BTH 二进制完全一致，避免 CeGCC 旧版 ws2bth.h 语法缺陷) */
#ifndef AF_BTH
    #define AF_BTH 32
#endif
#ifndef BTHPROTO_RFCOMM
    #define BTHPROTO_RFCOMM 0x0003
#endif
typedef uint64_t CE_BT_ADDR;
typedef struct _CE_SOCKADDR_BTH {
    USHORT     addressFamily;
    CE_BT_ADDR btAddr;
    GUID       serviceClassId;
    ULONG      port;
} CE_SOCKADDR_BTH;

/* 严格低内存预算常量 (<128MB RAM 设备，支持 320x240 ~ 1280x720 全分辨率自适应) */
#define CE_MAX_SCREEN_W          1280
#define CE_MAX_SCREEN_H          720
#define CE_DEFAULT_SCREEN_W      800
#define CE_DEFAULT_SCREEN_H      480
#define CE_MAX_VIDEO_BUF_BYTES   (1024 * 1024)   /* 硬上限 1MB */
#define CE_DEFAULT_VIDEO_BUF_KB  512
#define CE_AUDIO_CHUNK_BYTES     8192
#define CE_MAX_AUDIO_BUFFERS     6
#define CE_CTRL_PKT_MAX_BYTES    16384

/* 字节序辅助 (ARMv4I WinCE 为小端) */
static __inline uint16_t ce_read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static __inline uint32_t ce_read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static __inline uint16_t ce_read_u16_be(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static __inline uint32_t ce_read_u32_be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static __inline void ce_write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static __inline void ce_write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static __inline void ce_write_u16_be(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFF);
    p[1] = (uint8_t)(v & 0xFF);
}

static __inline void ce_write_u32_be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

/* 自适应停靠栏宽度: 确保所有主流 WinCE 分辨率下视频区均为 16 像素整倍数且 1:1 点对点直出 */
static __inline int ce_calc_stream_dock_w(int screen_w) {
    return (screen_w < 600) ? 48 : 64;
}

static __inline int ce_calc_standby_dock_w(int screen_w) {
    if (screen_w < 600) return 54;
    if (screen_w >= 960) return 76;
    return 72;
}

/* 内存状态诊断 (WinCE 6 GlobalMemoryStatus) */
typedef struct _CE_MEM_INFO {
    uint32_t total_phys_kb;
    uint32_t avail_phys_kb;
    uint32_t memory_load_pct;
} CE_MEM_INFO;

static __inline void ce_get_mem_info(CE_MEM_INFO *out) {
    MEMORYSTATUS ms;
    memset(&ms, 0, sizeof(ms));
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    out->total_phys_kb   = (uint32_t)(ms.dwTotalPhys / 1024);
    out->avail_phys_kb   = (uint32_t)(ms.dwAvailPhys / 1024);
    out->memory_load_pct = (uint32_t)ms.dwMemoryLoad;
}

/* 轻量日志宏 (调试时输出到 OutputDebugStringW，Release 零开销) */
#ifdef _DEBUG
    void ce_log_fmt(const char *tag, const char *fmt, ...);
    #define CE_LOG(tag, ...) ce_log_fmt(tag, __VA_ARGS__)
#else
    #define CE_LOG(tag, ...) ((void)0)
#endif

#endif /* CE_PLATFORM_H */
