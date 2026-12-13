/*
 * adb_driver.c - Open-Source WinCE 6.0 (ARMv4I) USB ADB Bulk Stream Driver
 * Author: EVOLZ
 * Version: 1.0.2
 * License: MIT
 *
 * Clean-room implementation exposing Android ADB USB interfaces
 * (Class=0xFF, SubClass=0x42, Protocol=0x01) as WinCE stream device "ADB1:".
 *
 * Key improvements over legacy closed-source ADB drivers:
 *   1. Full-duplex lock separation: ADB_Read (in_lock) and ADB_Write (out_lock)
 *      never block each other — zero 1000ms touch latency stalls.
 *   2. Automatic Zero-Length Packet (ZLP) termination on exact wMaxPacketSize
 *      multiples during ADB_Write — prevents adbd 512-byte boundary hangs.
 *   3. Supports both interface-level (255_66_1) and device-level (<VID>) attach,
 *      plus persistent pre-activated ADB1: stream mount for instant hot-plug.
 *   4. Refcounted hot-unplug teardown with active URB abort — zero UAF crashes.
 *   5. Direct COREDLL static binding (auto-resolves to k.coredll.dll in WinCE 6.0
 *      kernel mode) — zero LoadLibrary("coredll.dll") kernel failures.
 */

#include "ce_usb_ddk.h"
#include <stddef.h>
#include <string.h>

#define ADB_DRIVER_VERSION_STR "1.0.2"
#define ADB_DRIVER_AUTHOR_STR  "EVOLZ"

#define ADB_CLIENT_KEY         L"Drivers\\USB\\ClientDrivers\\ADB_Class"
#define ADB_DRIVER_ID          L"ADB_Class"
#define ADB_READ_TIMEOUT_MS    1000U
#define ADB_WRITE_TIMEOUT_MS   3000U
#define ADB_ZLP_TIMEOUT_MS     500U
#define ADB_ABORT_WAIT_MS      50U
#define ADB_MAX_XFER_CHUNK     16384U

/* Compile-time ABI verification against Microsoft WinCE 5.0/6.0 usbtypes.h & usbdi.h */
typedef char _chk_ep_sz[(sizeof(CE_USB_ENDPOINT) == 16) ? 1 : -1];
typedef char _chk_if_sz[(sizeof(CE_USB_INTERFACE) == 24) ? 1 : -1];
typedef char _chk_if_ep[(offsetof(CE_USB_INTERFACE, lpEndpoints) == 20) ? 1 : -1];
typedef char _chk_cfg_sz[(sizeof(CE_USB_CONFIGURATION) == 28) ? 1 : -1];
typedef char _chk_dev_sz[(sizeof(CE_USB_DEVICE) == 32) ? 1 : -1];
typedef char _chk_fn_sz[(sizeof(CE_USB_FUNCS) == 168) ? 1 : -1];
typedef char _chk_fn_gi[(offsetof(CE_USB_FUNCS, lpGetDeviceInfo) == 0x34) ? 1 : -1];
typedef char _chk_fn_op[(offsetof(CE_USB_FUNCS, lpOpenPipe) == 0x5C) ? 1 : -1];
typedef char _chk_fn_bk[(offsetof(CE_USB_FUNCS, lpIssueBulkTransfer) == 0x74) ? 1 : -1];
typedef char _chk_fn_st[(offsetof(CE_USB_FUNCS, lpGetTransferStatus) == 0x84) ? 1 : -1];
typedef char _chk_fn_ab[(offsetof(CE_USB_FUNCS, lpAbortTransfer) == 0x8C) ? 1 : -1];
typedef char _chk_fn_cl[(offsetof(CE_USB_FUNCS, lpCloseTransfer) == 0x90) ? 1 : -1];

/* Direct COREDLL imports: NK.EXE automatically binds these to k.coredll.dll in kernel mode */
extern HANDLE WINAPI ActivateDeviceEx(LPCWSTR lpszDevKey,
                                      LPCVOID lpRegEnts,
                                      DWORD cRegEnts,
                                      LPVOID lpvParam);
extern BOOL   WINAPI DeactivateDevice(HANDLE hDevice);

/* Optional dynamic USBD install/uninstall APIs (usbd.dll) */
typedef BOOL (WINAPI *PFN_RegisterClientDriverID)(LPCWSTR szUniqueDriverId);
typedef BOOL (WINAPI *PFN_RegisterClientSettings)(LPCWSTR szDriverLibFile,
                                                  LPCWSTR szUniqueDriverId,
                                                  LPCWSTR szReserved,
                                                  LPCCE_USB_DRIVER_SETTINGS lpDriverSettings);
typedef BOOL (WINAPI *PFN_UnRegisterClientSettings)(LPCWSTR szUniqueDriverId,
                                                    LPCWSTR szReserved,
                                                    LPCCE_USB_DRIVER_SETTINGS lpDriverSettings);

typedef struct _ADB_DEV {
    LONG                 ref_count;
    volatile LONG        unplugged;
    USB_HANDLE           h_usb;
    LPCCE_USB_FUNCS      funcs;

    USB_PIPE             in_pipe;
    USB_PIPE             out_pipe;
    WORD                 in_max_pkt;
    WORD                 out_max_pkt;

    CRITICAL_SECTION     in_lock;
    CRITICAL_SECTION     out_lock;
    HANDLE               in_event;
    HANDLE               out_event;
    volatile USB_TRANSFER cur_in_tx;
    volatile USB_TRANSFER cur_out_tx;
} ADB_DEV;

static CRITICAL_SECTION g_drv_lock;
static ADB_DEV         *g_active_usb = NULL;     /* Currently attached USB ADB device (+1 ref) */
static volatile LONG    g_stream_mounted = 0;    /* 1 while ADB1: stream instance is active    */
static int              g_stream_sentinel = 0x41444231; /* Non-zero context returned by ADB_Init */
static BYTE             g_zlp_dummy[4] = {0, 0, 0, 0};
static volatile LONG    g_open_fail_logged = 0;

/* ===================== Zero-CRT Kernel Trace Logger (COREDLL only) ===================== */
typedef struct _TRACE_BUF {
    char  s[256];
    DWORD len;
} TRACE_BUF;

static void tb_putc(TRACE_BUF *b, char c) {
    if (b->len + 1 < sizeof(b->s)) b->s[b->len++] = c;
}

static void tb_puts(TRACE_BUF *b, const char *str) {
    while (str && *str && b->len + 1 < sizeof(b->s)) {
        b->s[b->len++] = *str++;
    }
}

static void tb_hex(TRACE_BUF *b, DWORD v) {
    static const char hex[] = "0123456789ABCDEF";
    char tmp[8];
    int n = 0;
    tb_puts(b, "0x");
    if (v == 0) {
        tb_putc(b, '0');
        return;
    }
    while (v && n < 8) {
        tmp[n++] = hex[v & 0xFU];
        v >>= 4;
    }
    while (n > 0) tb_putc(b, tmp[--n]);
}

static void tb_dec(TRACE_BUF *b, DWORD v) {
    char tmp[12];
    int n = 0;
    if (v == 0) {
        tb_putc(b, '0');
        return;
    }
    while (v && n < 12) {
        DWORD q = 0;
        DWORD r = v;
        /* Avoid '/' and '%' so ARMv4I never pulls in __udivsi3/__umodsi3 from libgcc */
        while (r >= 1000000000U) { r -= 1000000000U; q += 100000000U; }
        while (r >= 100000000U)  { r -= 100000000U;  q += 10000000U;  }
        while (r >= 10000000U)   { r -= 10000000U;   q += 1000000U;   }
        while (r >= 1000000U)    { r -= 1000000U;    q += 100000U;    }
        while (r >= 100000U)     { r -= 100000U;     q += 10000U;     }
        while (r >= 10000U)      { r -= 10000U;      q += 1000U;      }
        while (r >= 1000U)       { r -= 1000U;       q += 100U;       }
        while (r >= 100U)        { r -= 100U;        q += 10U;        }
        while (r >= 10U)         { r -= 10U;         q += 1U;         }
        tmp[n++] = (char)('0' + r);
        v = q;
    }
    while (n > 0) tb_putc(b, tmp[--n]);
}

static void drv_trace_write(const TRACE_BUF *msg) {
    static const LPCWSTR paths[3] = {
        L"\\SDMEM\\Zlink\\adb_drv.log",
        L"\\Storage Card\\Zlink\\adb_drv.log",
        L"\\Windows\\adb_drv.log"
    };
    TRACE_BUF line;
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD written = 0;
    int i;

    line.len = 0;
    tb_putc(&line, '[');
    tb_dec(&line, GetTickCount());
    tb_puts(&line, "] ");
    for (i = 0; i < (int)msg->len && line.len + 3 < sizeof(line.s); i++) {
        line.s[line.len++] = msg->s[i];
    }
    tb_putc(&line, '\r');
    tb_putc(&line, '\n');

    for (i = 0; i < 3; i++) {
        h = CreateFileW(paths[i], GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
    }
    if (h != INVALID_HANDLE_VALUE) {
        SetFilePointer(h, 0, NULL, FILE_END);
        WriteFile(h, line.s, line.len, &written, NULL);
        CloseHandle(h);
    }
}

static void drv_trace_str(const char *s) {
    TRACE_BUF b;
    b.len = 0;
    tb_puts(&b, s);
    drv_trace_write(&b);
}

/* ===================== Refcount & Lifecycle Helpers ===================== */
static void adb_dev_addref(ADB_DEV *dev) {
    if (dev) InterlockedIncrement(&dev->ref_count);
}

static void adb_dev_close_pipes(ADB_DEV *dev) {
    if (!dev || !dev->funcs || !dev->funcs->lpClosePipe) return;
    EnterCriticalSection(&dev->in_lock);
    if (dev->in_pipe) {
        USB_PIPE p = dev->in_pipe;
        dev->in_pipe = NULL;
        dev->funcs->lpClosePipe(p);
    }
    LeaveCriticalSection(&dev->in_lock);

    EnterCriticalSection(&dev->out_lock);
    if (dev->out_pipe) {
        USB_PIPE p = dev->out_pipe;
        dev->out_pipe = NULL;
        dev->funcs->lpClosePipe(p);
    }
    LeaveCriticalSection(&dev->out_lock);
}

static void adb_dev_release(ADB_DEV *dev) {
    if (!dev) return;
    if (InterlockedDecrement(&dev->ref_count) == 0) {
        adb_dev_close_pipes(dev);
        if (dev->in_event)  { CloseHandle(dev->in_event);  dev->in_event = NULL; }
        if (dev->out_event) { CloseHandle(dev->out_event); dev->out_event = NULL; }
        DeleteCriticalSection(&dev->in_lock);
        DeleteCriticalSection(&dev->out_lock);
        LocalFree(dev);
    }
}

static void adb_dev_abort_io(ADB_DEV *dev) {
    if (!dev) return;
    InterlockedExchange(&dev->unplugged, 1);

    /* Abort any active Bulk transfers so blocked ADB_Read/ADB_Write wake immediately */
    if (dev->funcs) {
        if (dev->funcs->lpAbortTransfer) {
            USB_TRANSFER tx_in  = (USB_TRANSFER)InterlockedExchange((volatile LONG *)&dev->cur_in_tx, 0);
            USB_TRANSFER tx_out = (USB_TRANSFER)InterlockedExchange((volatile LONG *)&dev->cur_out_tx, 0);
            if (tx_in)  dev->funcs->lpAbortTransfer(tx_in, 0);
            if (tx_out) dev->funcs->lpAbortTransfer(tx_out, 0);
        } else if (dev->funcs->lpAbortPipeTransfers) {
            if (dev->in_pipe)  dev->funcs->lpAbortPipeTransfers(dev->in_pipe, 0);
            if (dev->out_pipe) dev->funcs->lpAbortPipeTransfers(dev->out_pipe, 0);
        }
    }
    if (dev->in_event)  SetEvent(dev->in_event);
    if (dev->out_event) SetEvent(dev->out_event);
}

/* ===================== Bulk Transfer Completion Callback ===================== */
static DWORD WINAPI adb_bulk_notify(LPVOID lpvNotifyParameter) {
    HANDLE hEv = (HANDLE)lpvNotifyParameter;
    if (hEv) SetEvent(hEv);
    return 0;
}

/* ===================== USB Hot-Unplug Notification ===================== */
static BOOL WINAPI adb_device_notify(LPVOID lpvNotifyParameter,
                                     DWORD dwCode,
                                     LPDWORD *dwInfo1,
                                     LPDWORD *dwInfo2,
                                     LPDWORD *dwInfo3,
                                     LPDWORD *dwInfo4) {
    ADB_DEV *dev = (ADB_DEV *)lpvNotifyParameter;
    int drop_global_ref = 0;
    (void)dwInfo1; (void)dwInfo2; (void)dwInfo3; (void)dwInfo4;

    if (!dev || dwCode != USB_CLOSE_DEVICE) {
        return FALSE;
    }

    /* Detach from global active slot first so new ADB_Open calls fail cleanly (err=110) */
    EnterCriticalSection(&g_drv_lock);
    if (g_active_usb == dev) {
        g_active_usb = NULL;
        drop_global_ref = 1;
    }
    LeaveCriticalSection(&g_drv_lock);

    /* Abort active URBs, wake blocked readers/writers, and close pipes before returning to USBD */
    adb_dev_abort_io(dev);
    adb_dev_close_pipes(dev);

    if (drop_global_ref) {
        adb_dev_release(dev);
    }

    /* Release the attachment reference held by USBD */
    drv_trace_str("Notify USB_CLOSE_DEVICE -> detached");
    adb_dev_release(dev);
    return TRUE;
}

/* ===================== ADB Interface & Endpoint Discovery ===================== */
static int is_adb_interface(LPCCE_USB_INTERFACE iface) {
    if (!iface || !iface->lpEndpoints) return 0;
    return (iface->Descriptor.bInterfaceClass    == ADB_USB_CLASS &&
            iface->Descriptor.bInterfaceSubClass == ADB_USB_SUBCLASS &&
            iface->Descriptor.bInterfaceProtocol == ADB_USB_PROTOCOL &&
            iface->Descriptor.bNumEndpoints      >= 2);
}

static void trace_iface(const char *tag, DWORD idx, LPCCE_USB_INTERFACE iface) {
    TRACE_BUF b;
    b.len = 0;
    tb_puts(&b, tag);
    tb_dec(&b, idx);
    tb_puts(&b, " cnt="); tb_dec(&b, iface->dwCount);
    tb_puts(&b, " num="); tb_dec(&b, iface->Descriptor.bInterfaceNumber);
    tb_puts(&b, " alt="); tb_dec(&b, iface->Descriptor.bAlternateSetting);
    tb_puts(&b, " cls="); tb_hex(&b, iface->Descriptor.bInterfaceClass);
    tb_puts(&b, "/");     tb_hex(&b, iface->Descriptor.bInterfaceSubClass);
    tb_puts(&b, "/");     tb_hex(&b, iface->Descriptor.bInterfaceProtocol);
    tb_puts(&b, " eps="); tb_dec(&b, iface->Descriptor.bNumEndpoints);
    tb_puts(&b, " lpEp="); tb_hex(&b, (DWORD)(uintptr_t)iface->lpEndpoints);
    drv_trace_write(&b);
}

static LPCCE_USB_INTERFACE find_adb_interface(USB_HANDLE hDevice,
                                              LPCCE_USB_FUNCS funcs,
                                              LPCCE_USB_INTERFACE hint) {
    LPCCE_USB_DEVICE dev_info;
    LPCCE_USB_CONFIGURATION cfg;
    DWORD i;

    if (hint) {
        trace_iface("HintIf#", 0, hint);
        if (is_adb_interface(hint)) {
            return hint;
        }
    }
    if (!funcs || !funcs->lpGetDeviceInfo) {
        drv_trace_str("FindIf: no lpGetDeviceInfo");
        return NULL;
    }
    dev_info = funcs->lpGetDeviceInfo(hDevice);
    if (!dev_info) {
        drv_trace_str("FindIf: lpGetDeviceInfo returned NULL");
        return NULL;
    }

    {
        TRACE_BUF b;
        b.len = 0;
        tb_puts(&b, "DevInfo cnt="); tb_dec(&b, dev_info->dwCount);
        tb_puts(&b, " VID="); tb_hex(&b, dev_info->Descriptor.idVendor);
        tb_puts(&b, " PID="); tb_hex(&b, dev_info->Descriptor.idProduct);
        tb_puts(&b, " cls="); tb_hex(&b, dev_info->Descriptor.bDeviceClass);
        tb_puts(&b, " nCfg="); tb_dec(&b, dev_info->Descriptor.bNumConfigurations);
        tb_puts(&b, " actCfg="); tb_hex(&b, (DWORD)(uintptr_t)dev_info->lpActiveConfig);
        tb_puts(&b, " cfgs="); tb_hex(&b, (DWORD)(uintptr_t)dev_info->lpConfigs);
        drv_trace_write(&b);
    }

    /* Strategy 1: Scan lpActiveConfig (or lpConfigs[0]) using actual dwCount stride */
    cfg = dev_info->lpActiveConfig;
    if (!cfg && dev_info->lpConfigs && dev_info->Descriptor.bNumConfigurations > 0) {
        cfg = &dev_info->lpConfigs[0];
    }
    if (cfg) {
        TRACE_BUF b;
        DWORD stride = sizeof(CE_USB_INTERFACE);
        const BYTE *base = (const BYTE *)cfg->lpInterfaces;
        b.len = 0;
        tb_puts(&b, "Cfg cnt="); tb_dec(&b, cfg->dwCount);
        tb_puts(&b, " nIf="); tb_dec(&b, cfg->dwNumInterfaces);
        tb_puts(&b, " lpIf="); tb_hex(&b, (DWORD)(uintptr_t)cfg->lpInterfaces);
        drv_trace_write(&b);

        if (base && cfg->dwNumInterfaces > 0) {
            DWORD first_cnt = ((LPCCE_USB_INTERFACE)base)->dwCount;
            if (first_cnt >= 20 && first_cnt <= 64) {
                stride = first_cnt;
            }
            for (i = 0; i < cfg->dwNumInterfaces && i < 16; i++) {
                LPCCE_USB_INTERFACE cand = (LPCCE_USB_INTERFACE)(base + i * stride);
                trace_iface("CfgIf#", i, cand);
                if (is_adb_interface(cand)) {
                    return cand;
                }
            }
        }
    }

    /* Strategy 2: Use USBD lpFindInterface (immune to any OEM struct stride differences) */
    if (funcs->lpFindInterface) {
        for (i = 0; i < 16; i++) {
            LPCCE_USB_INTERFACE cand = funcs->lpFindInterface(dev_info, (UCHAR)i, 0);
            if (!cand) continue;
            trace_iface("UsbdIf#", i, cand);
            if (is_adb_interface(cand)) {
                return cand;
            }
        }
    }
    return NULL;
}

/* ===================== DLL Entry Point ===================== */
BOOL WINAPI DllMain(HANDLE hInst, DWORD dwReason, LPVOID lpReserved) {
    (void)lpReserved;
    switch (dwReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls((HMODULE)hInst);
        InitializeCriticalSection(&g_drv_lock);
        drv_trace_str("=== adb_driver.dll v" ADB_DRIVER_VERSION_STR " (Author: " ADB_DRIVER_AUTHOR_STR ") ATTACH ===");
        break;
    case DLL_PROCESS_DETACH:
        DeleteCriticalSection(&g_drv_lock);
        break;
    default:
        break;
    }
    return TRUE;
}

/* ===================== USBD Client Registration Exports ===================== */
BOOL WINAPI USBInstallDriver(LPCWSTR szDriverLibFile) {
    HMODULE hUsbd;
    PFN_RegisterClientDriverID pRegId;
    PFN_RegisterClientSettings pRegSet;
    CE_USB_DRIVER_SETTINGS ds;
    BOOL ok = FALSE;

    if (!szDriverLibFile || !szDriverLibFile[0]) return FALSE;
    hUsbd = LoadLibraryW(L"usbd.dll");
    if (!hUsbd) return FALSE;

    pRegId  = (PFN_RegisterClientDriverID)GetProcAddressW(hUsbd, L"RegisterClientDriverID");
    pRegSet = (PFN_RegisterClientSettings)GetProcAddressW(hUsbd, L"RegisterClientSettings");

    if (pRegId && pRegSet) {
        memset(&ds, 0, sizeof(ds));
        ds.dwCount             = sizeof(ds);
        ds.dwVendorId          = USB_NO_INFO;
        ds.dwProductId         = USB_NO_INFO;
        ds.dwReleaseNumber     = USB_NO_INFO;
        ds.dwDeviceClass       = USB_NO_INFO;
        ds.dwDeviceSubClass    = USB_NO_INFO;
        ds.dwDeviceProtocol    = USB_NO_INFO;
        ds.dwInterfaceClass    = ADB_USB_CLASS;
        ds.dwInterfaceSubClass = ADB_USB_SUBCLASS;
        ds.dwInterfaceProtocol = ADB_USB_PROTOCOL;

        if (pRegId(ADB_DRIVER_ID)) {
            ok = pRegSet(szDriverLibFile, ADB_DRIVER_ID, NULL, &ds);
        }
    }

    FreeLibrary(hUsbd);
    return ok;
}

BOOL WINAPI USBUnInstallDriver(void) {
    HMODULE hUsbd;
    PFN_UnRegisterClientSettings pUnreg;
    CE_USB_DRIVER_SETTINGS ds;
    BOOL ok = FALSE;

    hUsbd = LoadLibraryW(L"usbd.dll");
    if (!hUsbd) return FALSE;

    pUnreg = (PFN_UnRegisterClientSettings)GetProcAddressW(hUsbd, L"UnRegisterClientSettings");
    if (pUnreg) {
        memset(&ds, 0, sizeof(ds));
        ds.dwCount             = sizeof(ds);
        ds.dwVendorId          = USB_NO_INFO;
        ds.dwProductId         = USB_NO_INFO;
        ds.dwReleaseNumber     = USB_NO_INFO;
        ds.dwDeviceClass       = USB_NO_INFO;
        ds.dwDeviceSubClass    = USB_NO_INFO;
        ds.dwDeviceProtocol    = USB_NO_INFO;
        ds.dwInterfaceClass    = ADB_USB_CLASS;
        ds.dwInterfaceSubClass = ADB_USB_SUBCLASS;
        ds.dwInterfaceProtocol = ADB_USB_PROTOCOL;
        ok = pUnreg(ADB_DRIVER_ID, NULL, &ds);
    }

    FreeLibrary(hUsbd);
    return ok;
}

BOOL WINAPI USBDeviceAttach(USB_HANDLE hDevice,
                            LPCCE_USB_FUNCS lpUsbFuncs,
                            LPCCE_USB_INTERFACE lpInterface,
                            LPCWSTR szUniqueDriverId,
                            LPBOOL fAcceptControl,
                            LPCCE_USB_DRIVER_SETTINGS lpDriverSettings,
                            DWORD dwUnused) {
    LPCCE_USB_INTERFACE adb_iface;
    const CE_USB_ENDPOINT_DESCRIPTOR *ep_in  = NULL;
    const CE_USB_ENDPOINT_DESCRIPTOR *ep_out = NULL;
    ADB_DEV *dev = NULL;
    ADB_DEV *prev = NULL;
    DWORD i;

    (void)szUniqueDriverId;
    (void)lpDriverSettings;
    (void)dwUnused;

    if (!fAcceptControl) return FALSE;
    *fAcceptControl = FALSE;

    {
        TRACE_BUF b;
        b.len = 0;
        tb_puts(&b, "USBDeviceAttach hDev="); tb_hex(&b, (DWORD)(uintptr_t)hDevice);
        tb_puts(&b, " lpIf="); tb_hex(&b, (DWORD)(uintptr_t)lpInterface);
        tb_puts(&b, " fnCnt="); tb_dec(&b, lpUsbFuncs ? lpUsbFuncs->dwCount : 0);
        tb_puts(&b, " mnt="); tb_dec(&b, (DWORD)g_stream_mounted);
        drv_trace_write(&b);
    }

    if (!hDevice || !lpUsbFuncs || !lpUsbFuncs->lpOpenPipe || !lpUsbFuncs->lpIssueBulkTransfer) {
        drv_trace_str("Attach FAIL: missing funcs");
        return FALSE;
    }

    adb_iface = find_adb_interface(hDevice, lpUsbFuncs, lpInterface);
    if (!adb_iface) {
        drv_trace_str("Attach FAIL: no ADB 0xFF/0x42/0x01 interface");
        return FALSE;
    }

    {
        DWORD ep_stride = sizeof(CE_USB_ENDPOINT);
        const BYTE *ep_base = (const BYTE *)adb_iface->lpEndpoints;
        if (ep_base && adb_iface->Descriptor.bNumEndpoints > 0) {
            DWORD first_ep_cnt = ((LPCCE_USB_ENDPOINT)ep_base)->dwCount;
            if (first_ep_cnt >= 12 && first_ep_cnt <= 64) {
                ep_stride = first_ep_cnt;
            }
        }
        for (i = 0; i < adb_iface->Descriptor.bNumEndpoints && i < 16; i++) {
            const CE_USB_ENDPOINT_DESCRIPTOR *ep =
                &((LPCCE_USB_ENDPOINT)(ep_base + i * ep_stride))->Descriptor;
            if ((ep->bmAttributes & USB_ENDPOINT_TYPE_MASK) != USB_ENDPOINT_TYPE_BULK) {
                continue;
            }
            if (USB_ENDPOINT_DIRECTION_IN(ep->bEndpointAddress)) {
                if (!ep_in) ep_in = ep;
            } else {
                if (!ep_out) ep_out = ep;
            }
        }
    }
    if (!ep_in || !ep_out) {
        drv_trace_str("Attach FAIL: missing Bulk IN/OUT endpoints");
        return FALSE;
    }

    dev = (ADB_DEV *)LocalAlloc(LPTR, sizeof(ADB_DEV));
    if (!dev) return FALSE;

    dev->ref_count   = 1; /* Held by USBD until USB_CLOSE_DEVICE */
    dev->unplugged   = 0;
    dev->h_usb       = hDevice;
    dev->funcs       = lpUsbFuncs;
    dev->in_max_pkt  = (ep_in->wMaxPacketSize  & 0x07FFU) ? (WORD)(ep_in->wMaxPacketSize  & 0x07FFU) : 512;
    dev->out_max_pkt = (ep_out->wMaxPacketSize & 0x07FFU) ? (WORD)(ep_out->wMaxPacketSize & 0x07FFU) : 512;

    InitializeCriticalSection(&dev->in_lock);
    InitializeCriticalSection(&dev->out_lock);
    dev->in_event  = CreateEventW(NULL, FALSE, FALSE, NULL);
    dev->out_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!dev->in_event || !dev->out_event) {
        drv_trace_str("Attach FAIL: CreateEvent");
        adb_dev_release(dev);
        return FALSE;
    }

    dev->in_pipe  = lpUsbFuncs->lpOpenPipe(hDevice, ep_in);
    dev->out_pipe = lpUsbFuncs->lpOpenPipe(hDevice, ep_out);
    if (!dev->in_pipe || !dev->out_pipe) {
        TRACE_BUF b;
        b.len = 0;
        tb_puts(&b, "Attach FAIL: OpenPipe in="); tb_hex(&b, (DWORD)(uintptr_t)dev->in_pipe);
        tb_puts(&b, " out="); tb_hex(&b, (DWORD)(uintptr_t)dev->out_pipe);
        drv_trace_write(&b);
        adb_dev_release(dev);
        return FALSE;
    }

    if (lpUsbFuncs->lpRegisterNotificationRoutine) {
        if (!lpUsbFuncs->lpRegisterNotificationRoutine(hDevice, adb_device_notify, dev)) {
            drv_trace_str("Attach FAIL: RegisterNotificationRoutine");
            adb_dev_close_pipes(dev);
            adb_dev_release(dev);
            return FALSE;
        }
    }

    /* Bind as the active USB ADB transport for ADB1: */
    EnterCriticalSection(&g_drv_lock);
    prev = g_active_usb;
    adb_dev_addref(dev); /* Global active slot reference */
    g_active_usb = dev;
    LeaveCriticalSection(&g_drv_lock);

    if (prev) {
        adb_dev_abort_io(prev);
        adb_dev_release(prev);
    }

    /* If ADB1: was not already pre-activated by ZCarlink, mount it now via kernel ActivateDeviceEx */
    if (!g_stream_mounted) {
        HANDLE hAct = ActivateDeviceEx(ADB_CLIENT_KEY, NULL, 0, NULL);
        if (!hAct && !g_stream_mounted) {
            TRACE_BUF b;
            b.len = 0;
            tb_puts(&b, "Attach FAIL: ActivateDeviceEx err="); tb_dec(&b, GetLastError());
            drv_trace_write(&b);
            EnterCriticalSection(&g_drv_lock);
            if (g_active_usb == dev) {
                g_active_usb = NULL;
                LeaveCriticalSection(&g_drv_lock);
                adb_dev_release(dev);
            } else {
                LeaveCriticalSection(&g_drv_lock);
            }
            if (lpUsbFuncs->lpUnRegisterNotificationRoutine) {
                lpUsbFuncs->lpUnRegisterNotificationRoutine(hDevice, adb_device_notify, dev);
            }
            adb_dev_close_pipes(dev);
            adb_dev_release(dev);
            return FALSE;
        }
    }

    {
        TRACE_BUF b;
        b.len = 0;
        tb_puts(&b, "Attach OK! inEp="); tb_hex(&b, ep_in->bEndpointAddress);
        tb_puts(&b, " outEp="); tb_hex(&b, ep_out->bEndpointAddress);
        tb_puts(&b, " maxPkt="); tb_dec(&b, dev->out_max_pkt);
        drv_trace_write(&b);
    }

    *fAcceptControl = TRUE;
    return TRUE;
}

/* ===================== WinCE Stream Driver Exports (ADB1:) ===================== */
DWORD WINAPI ADB_Init(DWORD dwContext, LPCVOID lpvBusContext) {
    (void)dwContext;
    (void)lpvBusContext;
    InterlockedExchange(&g_stream_mounted, 1);
    drv_trace_str("ADB_Init OK (ADB1: mounted)");
    return (DWORD)(uintptr_t)&g_stream_sentinel;
}

BOOL WINAPI ADB_Deinit(DWORD hDeviceContext) {
    (void)hDeviceContext;
    InterlockedExchange(&g_stream_mounted, 0);
    drv_trace_str("ADB_Deinit");
    return TRUE;
}

DWORD WINAPI ADB_Open(DWORD hDeviceContext, DWORD AccessCode, DWORD ShareMode) {
    ADB_DEV *dev = NULL;
    (void)hDeviceContext;
    (void)AccessCode;
    (void)ShareMode;

    EnterCriticalSection(&g_drv_lock);
    if (g_active_usb && !g_active_usb->unplugged) {
        dev = g_active_usb;
        adb_dev_addref(dev); /* Open handle reference */
    }
    LeaveCriticalSection(&g_drv_lock);

    if (!dev) {
        if (InterlockedExchange(&g_open_fail_logged, 1) == 0) {
            drv_trace_str("ADB_Open -> err=110 (waiting for USBDeviceAttach)");
        }
        SetLastError(ERROR_OPEN_FAILED);
        return 0;
    }
    InterlockedExchange(&g_open_fail_logged, 0);
    drv_trace_str("ADB_Open -> OK!");
    return (DWORD)(uintptr_t)dev;
}

BOOL WINAPI ADB_Close(DWORD hOpenContext) {
    ADB_DEV *dev = (ADB_DEV *)hOpenContext;
    if (!dev) return FALSE;
    adb_dev_release(dev);
    return TRUE;
}

DWORD WINAPI ADB_Read(DWORD hOpenContext, LPVOID pBuffer, DWORD Count) {
    ADB_DEV *dev = (ADB_DEV *)hOpenContext;
    USB_TRANSFER hTx;
    DWORD transferred = 0;
    DWORD usb_err = USB_NO_ERROR;
    DWORD chunk;
    DWORD wr;

    if (!dev || !pBuffer) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return (DWORD)-1;
    }
    if (Count == 0) return 0;
    if (dev->unplugged || !dev->in_pipe || !dev->funcs) {
        SetLastError(ERROR_DEV_NOT_EXIST);
        return (DWORD)-1;
    }

    chunk = (Count > ADB_MAX_XFER_CHUNK) ? ADB_MAX_XFER_CHUNK : Count;

    EnterCriticalSection(&dev->in_lock);
    if (dev->unplugged || !dev->in_pipe) {
        LeaveCriticalSection(&dev->in_lock);
        SetLastError(ERROR_DEV_NOT_EXIST);
        return (DWORD)-1;
    }

    ResetEvent(dev->in_event);
    hTx = dev->funcs->lpIssueBulkTransfer(
        dev->in_pipe,
        adb_bulk_notify,
        dev->in_event,
        USB_IN_TRANSFER | USB_SHORT_TRANSFER_OK,
        chunk,
        pBuffer,
        0
    );
    if (!hTx) {
        LeaveCriticalSection(&dev->in_lock);
        SetLastError(ERROR_GEN_FAILURE);
        return (DWORD)-1;
    }

    InterlockedExchange((volatile LONG *)&dev->cur_in_tx, (LONG)hTx);
    wr = WaitForSingleObject(dev->in_event, ADB_READ_TIMEOUT_MS);
    InterlockedExchange((volatile LONG *)&dev->cur_in_tx, 0);

    if (wr == WAIT_TIMEOUT) {
        /* 1000ms idle timeout: abort URB, wait briefly for HCD callback, then close */
        if (dev->funcs->lpAbortTransfer) dev->funcs->lpAbortTransfer(hTx, 0);
        WaitForSingleObject(dev->in_event, ADB_ABORT_WAIT_MS);
        if (dev->funcs->lpCloseTransfer) dev->funcs->lpCloseTransfer(hTx);
        LeaveCriticalSection(&dev->in_lock);
        return dev->unplugged ? (DWORD)-1 : 0;
    }

    if (dev->funcs->lpGetTransferStatus) {
        dev->funcs->lpGetTransferStatus(hTx, &transferred, &usb_err);
    }
    if (dev->funcs->lpCloseTransfer) {
        dev->funcs->lpCloseTransfer(hTx);
    }

    if (usb_err == USB_STALL_ERROR && !dev->unplugged && dev->funcs->lpResetPipe) {
        dev->funcs->lpResetPipe(dev->in_pipe);
        LeaveCriticalSection(&dev->in_lock);
        return 0;
    }

    LeaveCriticalSection(&dev->in_lock);

    if (dev->unplugged || (usb_err != USB_NO_ERROR && transferred == 0)) {
        SetLastError(dev->unplugged ? ERROR_DEV_NOT_EXIST : ERROR_GEN_FAILURE);
        return (DWORD)-1;
    }
    return transferred;
}

DWORD WINAPI ADB_Write(DWORD hOpenContext, LPCVOID pBuffer, DWORD Count) {
    ADB_DEV *dev = (ADB_DEV *)hOpenContext;
    USB_TRANSFER hTx;
    DWORD transferred = 0;
    DWORD usb_err = USB_NO_ERROR;
    DWORD chunk;
    DWORD wr;

    if (!dev || (!pBuffer && Count > 0)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return (DWORD)-1;
    }
    if (Count == 0) return 0;
    if (dev->unplugged || !dev->out_pipe || !dev->funcs) {
        SetLastError(ERROR_DEV_NOT_EXIST);
        return (DWORD)-1;
    }

    chunk = (Count > ADB_MAX_XFER_CHUNK) ? ADB_MAX_XFER_CHUNK : Count;

    EnterCriticalSection(&dev->out_lock);
    if (dev->unplugged || !dev->out_pipe) {
        LeaveCriticalSection(&dev->out_lock);
        SetLastError(ERROR_DEV_NOT_EXIST);
        return (DWORD)-1;
    }

    ResetEvent(dev->out_event);
    hTx = dev->funcs->lpIssueBulkTransfer(
        dev->out_pipe,
        adb_bulk_notify,
        dev->out_event,
        USB_OUT_TRANSFER,
        chunk,
        (LPVOID)pBuffer,
        0
    );
    if (!hTx) {
        LeaveCriticalSection(&dev->out_lock);
        SetLastError(ERROR_GEN_FAILURE);
        return (DWORD)-1;
    }

    InterlockedExchange((volatile LONG *)&dev->cur_out_tx, (LONG)hTx);
    wr = WaitForSingleObject(dev->out_event, ADB_WRITE_TIMEOUT_MS);
    InterlockedExchange((volatile LONG *)&dev->cur_out_tx, 0);

    if (wr == WAIT_TIMEOUT) {
        if (dev->funcs->lpAbortTransfer) dev->funcs->lpAbortTransfer(hTx, 0);
        WaitForSingleObject(dev->out_event, ADB_ABORT_WAIT_MS);
        if (dev->funcs->lpCloseTransfer) dev->funcs->lpCloseTransfer(hTx);
        LeaveCriticalSection(&dev->out_lock);
        SetLastError(ERROR_TIMEOUT);
        return (DWORD)-1;
    }

    if (dev->funcs->lpGetTransferStatus) {
        dev->funcs->lpGetTransferStatus(hTx, &transferred, &usb_err);
    }
    if (dev->funcs->lpCloseTransfer) {
        dev->funcs->lpCloseTransfer(hTx);
    }

    if (usb_err == USB_STALL_ERROR && !dev->unplugged && dev->funcs->lpResetPipe) {
        dev->funcs->lpResetPipe(dev->out_pipe);
        LeaveCriticalSection(&dev->out_lock);
        SetLastError(ERROR_GEN_FAILURE);
        return (DWORD)-1;
    }

    /* Send Zero-Length Packet (ZLP) on exact wMaxPacketSize multiples so adbd never hangs.
     * Avoids '%' so ARMv4I never pulls in __umodsi3 from libgcc_s_sjlj-1.dll. */
    if (!dev->unplugged && usb_err == USB_NO_ERROR && transferred > 0 && dev->out_max_pkt > 0) {
        DWORD pkt = dev->out_max_pkt;
        int is_exact_mult;
        if ((pkt & (pkt - 1U)) == 0U) {
            is_exact_mult = ((transferred & (pkt - 1U)) == 0U);
        } else {
            DWORD rem = transferred;
            while (rem >= pkt) rem -= pkt;
            is_exact_mult = (rem == 0U);
        }
        if (is_exact_mult) {
            USB_TRANSFER zlp;
            ResetEvent(dev->out_event);
            zlp = dev->funcs->lpIssueBulkTransfer(
                dev->out_pipe,
                adb_bulk_notify,
                dev->out_event,
                USB_OUT_TRANSFER,
                0,
                g_zlp_dummy,
                0
            );
            if (zlp) {
                InterlockedExchange((volatile LONG *)&dev->cur_out_tx, (LONG)zlp);
                if (WaitForSingleObject(dev->out_event, ADB_ZLP_TIMEOUT_MS) == WAIT_TIMEOUT) {
                    if (dev->funcs->lpAbortTransfer) dev->funcs->lpAbortTransfer(zlp, 0);
                    WaitForSingleObject(dev->out_event, ADB_ABORT_WAIT_MS);
                }
                InterlockedExchange((volatile LONG *)&dev->cur_out_tx, 0);
                if (dev->funcs->lpCloseTransfer) dev->funcs->lpCloseTransfer(zlp);
            }
        }
    }

    LeaveCriticalSection(&dev->out_lock);

    if (dev->unplugged || usb_err != USB_NO_ERROR) {
        SetLastError(dev->unplugged ? ERROR_DEV_NOT_EXIST : ERROR_GEN_FAILURE);
        return (DWORD)-1;
    }
    return transferred;
}

DWORD WINAPI ADB_Seek(DWORD hOpenContext, long Amount, WORD Type) {
    (void)hOpenContext; (void)Amount; (void)Type;
    return (DWORD)-1;
}

BOOL WINAPI ADB_IOControl(DWORD hOpenContext,
                          DWORD dwCode,
                          PBYTE pBufIn,
                          DWORD dwLenIn,
                          PBYTE pBufOut,
                          DWORD dwLenOut,
                          PDWORD pdwActualOut) {
    (void)hOpenContext; (void)dwCode; (void)pBufIn; (void)dwLenIn;
    (void)pBufOut; (void)dwLenOut; (void)pdwActualOut;
    return FALSE;
}

void WINAPI ADB_PowerUp(DWORD hDeviceContext) {
    (void)hDeviceContext;
}

void WINAPI ADB_PowerDown(DWORD hDeviceContext) {
    (void)hDeviceContext;
}
