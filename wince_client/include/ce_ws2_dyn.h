#ifndef CE_WS2_DYN_H
#define CE_WS2_DYN_H

#include "ce_platform.h"

/*
 * WinCE 6.0 动态 Winsock2 加载层:
 *   彻底去除对 WS2.dll 的静态导入依赖！
 *   运行时依次尝试 LoadLibraryW(L"ws2.dll") -> LoadLibraryW(L"winsock.dll")。
 *   即使某些精简版 SiRF Atlas V 导航机 ROM 缺失 ws2.dll 或缺少部分导出符号，
 *   ZCarlink.exe 依然可以 100% 正常启动并进入主界面运行 USB 通道！
 */

typedef int    (WSAAPI *PFN_WSAStartup)(WORD, LPWSADATA);
typedef int    (WSAAPI *PFN_WSACleanup)(void);
typedef SOCKET (WSAAPI *PFN_socket)(int, int, int);
typedef int    (WSAAPI *PFN_bind)(SOCKET, const struct sockaddr *, int);
typedef int    (WSAAPI *PFN_listen)(SOCKET, int);
typedef SOCKET (WSAAPI *PFN_accept)(SOCKET, struct sockaddr *, int *);
typedef int    (WSAAPI *PFN_closesocket)(SOCKET);
typedef int    (WSAAPI *PFN_setsockopt)(SOCKET, int, int, const char *, int);
typedef int    (WSAAPI *PFN_send)(SOCKET, const char *, int, int);
typedef int    (WSAAPI *PFN_recv)(SOCKET, char *, int, int);
typedef int    (WSAAPI *PFN_sendto)(SOCKET, const char *, int, int, const struct sockaddr *, int);
typedef int    (WSAAPI *PFN_recvfrom)(SOCKET, char *, int, int, struct sockaddr *, int *);
typedef int    (WSAAPI *PFN_select)(int, fd_set *, fd_set *, fd_set *, const struct timeval *);
typedef int    (WSAAPI *PFN_gethostname)(char *, int);
typedef struct hostent * (WSAAPI *PFN_gethostbyname)(const char *);

typedef struct _CE_WS2_API {
    HMODULE           h_dll;
    int               ready;
    char              dll_loaded[32];
    PFN_WSAStartup    pWSAStartup;
    PFN_WSACleanup    pWSACleanup;
    PFN_socket        psocket;
    PFN_bind          pbind;
    PFN_listen        plisten;
    PFN_accept        paccept;
    PFN_closesocket   pclosesocket;
    PFN_setsockopt    psetsockopt;
    PFN_send          psend;
    PFN_recv          precv;
    PFN_sendto        psendto;
    PFN_recvfrom      precvfrom;
    PFN_select        pselect;
    PFN_gethostname   pgethostname;
    PFN_gethostbyname pgethostbyname;
} CE_WS2_API;

extern CE_WS2_API g_ws2;

int  ce_ws2_init(void);
void ce_ws2_shutdown(void);
int  ce_ws2_is_ready(void);

/* 纯 C 内联字节序与 IP 格式化 (零 WS2 依赖) */
static __inline uint16_t ce_htons(uint16_t v) {
    return (uint16_t)((v << 8) | (v >> 8));
}

static __inline uint32_t ce_htonl(uint32_t v) {
    return ((v & 0x000000FFUL) << 24) |
           ((v & 0x0000FF00UL) << 8)  |
           ((v & 0x00FF0000UL) >> 8)  |
           ((v & 0xFF000000UL) >> 24);
}

void ce_ipv4_to_str(uint32_t ip_net_order, char *out, size_t max_len);

/* 启动诊断日志 (写入 ZCarlink.exe 同目录 zcarlink_boot.log) */
void ce_boot_log(const char *msg);

#endif /* CE_WS2_DYN_H */
