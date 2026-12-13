#include "ce_ws2_dyn.h"

CE_WS2_API g_ws2;

#ifndef ZCARLINK_NO_WIFI
static FARPROC load_sym(HMODULE h, const char *name_a, const WCHAR *name_w) {
#ifdef _WIN32_WCE
    (void)name_a;
    return GetProcAddressW(h, name_w);
#else
    (void)name_w;
    return GetProcAddress(h, name_a);
#endif
}

int ce_ws2_init(void) {
    WSADATA wsa;
    memset(&g_ws2, 0, sizeof(g_ws2));

    g_ws2.h_dll = LoadLibraryW(L"ws2.dll");
    if (g_ws2.h_dll) {
        strcpy(g_ws2.dll_loaded, "ws2.dll");
    } else {
        g_ws2.h_dll = LoadLibraryW(L"winsock.dll");
        if (g_ws2.h_dll) {
            strcpy(g_ws2.dll_loaded, "winsock.dll");
        }
    }

    if (!g_ws2.h_dll) {
        strcpy(g_ws2.dll_loaded, "NONE");
        ce_boot_log("WS2 dynamic load failed (neither ws2.dll nor winsock.dll found)");
        return -1;
    }

    g_ws2.pWSAStartup    = (PFN_WSAStartup)load_sym(g_ws2.h_dll, "WSAStartup", L"WSAStartup");
    g_ws2.pWSACleanup    = (PFN_WSACleanup)load_sym(g_ws2.h_dll, "WSACleanup", L"WSACleanup");
    g_ws2.psocket        = (PFN_socket)load_sym(g_ws2.h_dll, "socket", L"socket");
    g_ws2.pbind          = (PFN_bind)load_sym(g_ws2.h_dll, "bind", L"bind");
    g_ws2.plisten        = (PFN_listen)load_sym(g_ws2.h_dll, "listen", L"listen");
    g_ws2.paccept        = (PFN_accept)load_sym(g_ws2.h_dll, "accept", L"accept");
    g_ws2.pclosesocket   = (PFN_closesocket)load_sym(g_ws2.h_dll, "closesocket", L"closesocket");
    g_ws2.psetsockopt    = (PFN_setsockopt)load_sym(g_ws2.h_dll, "setsockopt", L"setsockopt");
    g_ws2.psend          = (PFN_send)load_sym(g_ws2.h_dll, "send", L"send");
    g_ws2.precv          = (PFN_recv)load_sym(g_ws2.h_dll, "recv", L"recv");
    g_ws2.psendto        = (PFN_sendto)load_sym(g_ws2.h_dll, "sendto", L"sendto");
    g_ws2.precvfrom      = (PFN_recvfrom)load_sym(g_ws2.h_dll, "recvfrom", L"recvfrom");
    g_ws2.pselect        = (PFN_select)load_sym(g_ws2.h_dll, "select", L"select");
    g_ws2.pgethostname   = (PFN_gethostname)load_sym(g_ws2.h_dll, "gethostname", L"gethostname");
    g_ws2.pgethostbyname = (PFN_gethostbyname)load_sym(g_ws2.h_dll, "gethostbyname", L"gethostbyname");

    if (!g_ws2.pWSAStartup || !g_ws2.psocket || !g_ws2.pbind || !g_ws2.plisten ||
        !g_ws2.paccept || !g_ws2.pclosesocket || !g_ws2.psend || !g_ws2.precv || !g_ws2.pselect) {
        ce_boot_log("WS2 missing core socket exports, running USB-only mode");
        FreeLibrary(g_ws2.h_dll);
        g_ws2.h_dll = NULL;
        return -1;
    }

    if (g_ws2.pWSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        if (g_ws2.pWSAStartup(MAKEWORD(1, 1), &wsa) != 0) {
            ce_boot_log("WSAStartup failed");
            return -1;
        }
    }

    g_ws2.ready = 1;
    ce_boot_log("WS2 dynamic load OK");
    return 0;
}

void ce_ws2_shutdown(void) {
    if (g_ws2.ready && g_ws2.pWSACleanup) {
        g_ws2.pWSACleanup();
    }
    if (g_ws2.h_dll) {
        FreeLibrary(g_ws2.h_dll);
        g_ws2.h_dll = NULL;
    }
    g_ws2.ready = 0;
}

int ce_ws2_is_ready(void) {
    return g_ws2.ready;
}
#else
int ce_ws2_init(void) { return -1; }
void ce_ws2_shutdown(void) { }
int ce_ws2_is_ready(void) { return 0; }
#endif

void ce_ipv4_to_str(uint32_t ip_net_order, char *out, size_t max_len) {
    const uint8_t *b = (const uint8_t *)&ip_net_order;
    char tmp[32];
    if (!out || max_len == 0) return;
    sprintf(tmp, "%u.%u.%u.%u", (unsigned)b[0], (unsigned)b[1], (unsigned)b[2], (unsigned)b[3]);
    strncpy(out, tmp, max_len - 1);
    out[max_len - 1] = '\0';
}

void ce_boot_log(const char *msg) {
    WCHAR path[260];
    WCHAR *slash;
    HANDLE hf;
    DWORD written = 0;
    char line[200];

    if (!msg) return;
    if (GetModuleFileNameW(NULL, path, 230) == 0) return;
    slash = wcsrchr(path, L'\\');
    if (slash) wcscpy(slash + 1, L"zcarlink_boot.log");
    else wcscpy(path, L"zcarlink_boot.log");

    hf = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                     OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return;
    SetFilePointer(hf, 0, NULL, FILE_END);
    sprintf(line, "[%lu] %.160s\r\n", (unsigned long)GetTickCount(), msg);
    WriteFile(hf, line, (DWORD)strlen(line), &written, NULL);
    CloseHandle(hf);
}
