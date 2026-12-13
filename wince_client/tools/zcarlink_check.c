/*
 * ZCarlink_Check.exe —— WinCE 6.0 车机兼容性与硬件编解码(VPU/DirectDraw/DirectShow)探测工具
 * Author: EVOLZ
 * Version: 2.15.0
 *
 * 用途:
 *   1. 检查主程序静态导入的全部 COREDLL 函数在本机 ROM 是否齐全
 *   2. 检查 adb_driver.dll / 注册表 / ADB1: 设备 / ws2.dll / 音频 / 屏幕 / 内存
 *   3. [HW-XRAY] 深度探测车机芯片平台、显示驱动、全部活跃内核驱动(VPU/VDE/MDP/JPG/G2D)、
 *      DirectDraw / DirectShow 硬件解码 Filter 与 \Windows\ 硬件编解码 DLL
 *   4. 结果写入同目录 zcarlink_check.txt，并弹窗显示摘要
 */
#include <windows.h>
#include "zcarlink_check_imports.h"   /* 构建时由 objdump 自动生成: g_req_names[] */

#define CHECK_VERSION  "2.15.0"
#define CHECK_VERSIONW L"2.15.0"

#ifndef SPI_GETPLATFORMTYPE
#define SPI_GETPLATFORMTYPE 257
#endif
#ifndef SPI_GETOEMINFO
#define SPI_GETOEMINFO 258
#endif

typedef BOOL (WINAPI *PFN_GetVersionExW)(LPOSVERSIONINFOW);
typedef void (WINAPI *PFN_GlobalMemoryStatus)(LPMEMORYSTATUS);
typedef int  (WINAPI *PFN_GetSystemMetrics)(int);
typedef void (WINAPI *PFN_GetSystemInfo)(LPSYSTEM_INFO);
typedef BOOL (WINAPI *PFN_SystemParametersInfoW)(UINT, UINT, PVOID, UINT);
typedef LONG (WINAPI *PFN_RegOpenKeyExW)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
typedef LONG (WINAPI *PFN_RegCloseKey)(HKEY);
typedef LONG (WINAPI *PFN_RegEnumKeyExW)(HKEY, DWORD, LPWSTR, LPDWORD, LPDWORD, LPWSTR, LPDWORD, PFILETIME);
typedef LONG (WINAPI *PFN_RegEnumValueW)(HKEY, DWORD, LPWSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG (WINAPI *PFN_RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef HANDLE (WINAPI *PFN_FindFirstFileW)(LPCWSTR, LPWIN32_FIND_DATAW);
typedef BOOL   (WINAPI *PFN_FindNextFileW)(HANDLE, LPWIN32_FIND_DATAW);
typedef BOOL   (WINAPI *PFN_FindClose)(HANDLE);

static PFN_RegOpenKeyExW    g_pRegOpen  = 0;
static PFN_RegCloseKey      g_pRegClose = 0;
static PFN_RegEnumKeyExW    g_pRegEnumK = 0;
static PFN_RegEnumValueW    g_pRegEnumV = 0;
static PFN_RegQueryValueExW g_pRegQuery = 0;

static char  g_out[65536];
static int   g_pos = 0;

static void out_c(char c) {
    if (g_pos < (int)sizeof(g_out) - 1) g_out[g_pos++] = c;
    g_out[g_pos] = 0;
}
static void out_s(const char *s) {
    while (*s && g_pos < (int)sizeof(g_out) - 1) g_out[g_pos++] = *s++;
    g_out[g_pos] = 0;
}
static void out_ws(const WCHAR *s) {
    while (*s && g_pos < (int)sizeof(g_out) - 1) {
        WCHAR c = *s++;
        g_out[g_pos++] = (c < 128) ? (char)c : '?';
    }
    g_out[g_pos] = 0;
}
static void out_u(unsigned long v) {
    char tmp[16];
    int n = 0;
    if (v == 0) { out_c('0'); return; }
    while (v && n < 15) {
        unsigned long q = v / 10;
        tmp[n++] = (char)('0' + (v - q * 10));
        v = q;
    }
    while (n > 0) out_c(tmp[--n]);
}
static void out_hex(unsigned long v) {
    static const char hx[] = "0123456789ABCDEF";
    int shift;
    out_s("0x");
    for (shift = 28; shift >= 0; shift -= 4) {
        out_c(hx[(v >> shift) & 0xF]);
    }
}
static void out_nl(void) { out_s("\r\n"); }

static void wcopy(WCHAR *d, const WCHAR *s) { while ((*d++ = *s++) != 0) {} }
static WCHAR *wlast_slash(WCHAR *s) {
    WCHAR *r = 0;
    for (; *s; s++) if (*s == L'\\') r = s;
    return r;
}

static char to_lower_a(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int wstr_contains_ci(const WCHAR *hay, const char *needle) {
    int i, j;
    if (!hay || !needle || !needle[0]) return 0;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j]; j++) {
            WCHAR hc = hay[i + j];
            if (!hc || hc >= 128) break;
            if (to_lower_a((char)hc) != to_lower_a(needle[j])) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

static int is_hw_codec_keyword(const WCHAR *s) {
    static const char *kw[] = {
        "vdec", "venc", "vpu", "h264", "avc", "codec", "dec", "enc",
        "jpg", "jpeg", "mfc", "mdp", "vpp", "g2d", "gpu", "dsp",
        "sirf", "csr", "atlas", "prima", "mtk", "mt33", "tcc", "telechip",
        "sunplus", "cedar", "omx", "ddraw", "quartz", "dshow", "msdmo",
        "ddi", "disp", "lcd", "ovl", "overlay", "blt", "video", "media",
        "mp4", "mpg", "mpeg", "xvid", "divx", "wmv", "rmvb", "imaging",
        "d3d", "egl", "gles", "img", "cam", "hw", "player", "render",
        0
    };
    int i;
    for (i = 0; kw[i]; i++) {
        if (wstr_contains_ci(s, kw[i])) return 1;
    }
    return 0;
}

static int file_exists(const WCHAR *p) {
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
}

static int reg_read_sz(HKEY hk, const WCHAR *val, WCHAR *buf, DWORD buf_chars) {
    DWORD type = 0, cb = buf_chars * sizeof(WCHAR);
    if (!g_pRegQuery) return 0;
    buf[0] = 0;
    if (g_pRegQuery(hk, val, NULL, &type, (LPBYTE)buf, &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        buf[buf_chars - 1] = 0;
        return 1;
    }
    return 0;
}

static void probe_hw_xray(HMODULE core) {
    PFN_GetSystemInfo pSysInfo;
    PFN_SystemParametersInfoW pSpi;
    PFN_FindFirstFileW pFindFirst;
    PFN_FindNextFileW  pFindNext;
    PFN_FindClose      pFindClose;
    int i;

    out_s("================ [HW-XRAY] Hardware Codec & GPU Probe ================"); out_nl();

    /* A. 平台 / OEM / CPU 信息 */
    pSpi = (PFN_SystemParametersInfoW)GetProcAddressW(core, L"SystemParametersInfoW");
    if (pSpi) {
        WCHAR buf[128];
        buf[0] = 0;
        if (pSpi(SPI_GETPLATFORMTYPE, sizeof(buf), buf, 0)) {
            out_s("[HW-Platform] "); out_ws(buf); out_nl();
        }
        buf[0] = 0;
        if (pSpi(SPI_GETOEMINFO, sizeof(buf), buf, 0)) {
            out_s("[HW-OEMInfo]  "); out_ws(buf); out_nl();
        }
    }
    pSysInfo = (PFN_GetSystemInfo)GetProcAddressW(core, L"GetSystemInfo");
    if (pSysInfo) {
        SYSTEM_INFO si;
        BYTE *b = (BYTE *)&si;
        for (i = 0; i < (int)sizeof(si); i++) b[i] = 0;
        pSysInfo(&si);
        out_s("[HW-CPU] arch="); out_u(si.wProcessorArchitecture);
        out_s(" type="); out_u(si.dwProcessorType);
        out_s(" level="); out_u(si.wProcessorLevel);
        out_s(" rev="); out_hex(si.wProcessorRevision);
        out_s(" cpus="); out_u(si.dwNumberOfProcessors); out_nl();
    }

    /* B. 显示驱动 (最直接暴露芯片方案: ddi_sirf / ddi_mt3360 / ddi_tcc / ddi_prima2 等) */
    if (g_pRegOpen && g_pRegClose && g_pRegEnumV) {
        HKEY hk;
        if (g_pRegOpen(HKEY_LOCAL_MACHINE, L"System\\GDI\\Drivers", 0, 0, &hk) == ERROR_SUCCESS) {
            DWORD idx = 0;
            out_s("[HW-GDI-Drivers]"); out_nl();
            for (idx = 0; idx < 32; idx++) {
                WCHAR vn[64], vs[160];
                DWORD vn_len = 64, type = 0, cb = sizeof(vs);
                LONG r = g_pRegEnumV(hk, idx, vn, &vn_len, NULL, &type, (LPBYTE)vs, &cb);
                if (r != ERROR_SUCCESS) break;
                if (type == REG_SZ || type == REG_EXPAND_SZ) {
                    vs[159] = 0;
                    out_s("   "); out_ws(vn); out_s(" = "); out_ws(vs); out_nl();
                } else if (type == REG_DWORD && cb >= 4) {
                    DWORD dv = (DWORD)vs[0] | ((DWORD)vs[1] << 16);
                    out_s("   "); out_ws(vn); out_s(" = "); out_u(dv); out_nl();
                }
            }
            g_pRegClose(hk);
        }
    }

    /* C. 标准多媒体组件探测 (安全系统 DLL) */
    {
        static const WCHAR *std_dlls[] = {
            L"ddraw.dll", L"quartz.dll", L"imaging.dll", L"msdmo.dll",
            L"d3dm.dll", L"libEGL.dll", L"libGLES_CM.dll", L"libGLESv2.dll",
            L"wmpocx.dll",
            0
        };
        out_s("[HW-StdMedia]"); out_nl();
        for (i = 0; std_dlls[i]; i++) {
            HMODULE hm = LoadLibraryW(std_dlls[i]);
            out_s("   "); out_ws(std_dlls[i]); out_s(": ");
            if (hm) {
                out_s("LOADED");
                if (i == 0) {
                    out_s(" (DirectDrawCreate=");
                    out_s(GetProcAddressW(hm, L"DirectDrawCreate") ? "YES" : "NO");
                    out_s(", CreateEx=");
                    out_s(GetProcAddressW(hm, L"DirectDrawCreateEx") ? "YES" : "NO");
                    out_s(")");
                }
                FreeLibrary(hm);
            } else {
                out_s("absent");
            }
            out_nl();
        }
    }

    /* D. 全部活跃内核驱动 (HKLM\Drivers\Active) —— 寻找 VPU1:/VDE1:/MDP1:/JPG1:/G2D1:/MFC1: */
    if (g_pRegOpen && g_pRegClose && g_pRegEnumK && g_pRegQuery) {
        HKEY hkAct;
        if (g_pRegOpen(HKEY_LOCAL_MACHINE, L"Drivers\\Active", 0, 0, &hkAct) == ERROR_SUCCESS) {
            DWORD idx;
            out_s("[HW-ActiveDrivers]"); out_nl();
            for (idx = 0; idx < 128; idx++) {
                WCHAR sub[64];
                DWORD sub_len = 64;
                HKEY hkSub;
                if (g_pRegEnumK(hkAct, idx, sub, &sub_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                    break;
                }
                if (g_pRegOpen(hkAct, sub, 0, 0, &hkSub) == ERROR_SUCCESS) {
                    WCHAR name[32], key[160], dll[96];
                    int has_name = reg_read_sz(hkSub, L"Name", name, 32);
                    int has_key  = reg_read_sz(hkSub, L"Key", key, 160);
                    dll[0] = 0;
                    if (has_key) {
                        HKEY hkDrv;
                        if (g_pRegOpen(HKEY_LOCAL_MACHINE, key, 0, 0, &hkDrv) == ERROR_SUCCESS) {
                            reg_read_sz(hkDrv, L"Dll", dll, 96);
                            g_pRegClose(hkDrv);
                        }
                    }
                    out_s("   ["); out_ws(sub); out_s("] ");
                    out_ws(has_name ? name : L"-");
                    if (dll[0]) { out_s(" | dll="); out_ws(dll); }
                    if (has_key) { out_s(" | key="); out_ws(key); }
                    out_nl();
                    g_pRegClose(hkSub);
                }
            }
            g_pRegClose(hkAct);
        }

        /* E. HKLM\Drivers\BuiltIn 中与视频/解码/显示相关的候选驱动 */
        {
            HKEY hkBi;
            if (g_pRegOpen(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn", 0, 0, &hkBi) == ERROR_SUCCESS) {
                DWORD idx;
                out_s("[HW-BuiltIn-Video/Codec]"); out_nl();
                for (idx = 0; idx < 256; idx++) {
                    WCHAR sub[80];
                    DWORD sub_len = 80;
                    HKEY hkSub;
                    if (g_pRegEnumK(hkBi, idx, sub, &sub_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                        break;
                    }
                    if (g_pRegOpen(hkBi, sub, 0, 0, &hkSub) == ERROR_SUCCESS) {
                        WCHAR dll[96], pref[16];
                        int hd = reg_read_sz(hkSub, L"Dll", dll, 96);
                        int hp = reg_read_sz(hkSub, L"Prefix", pref, 16);
                        if (is_hw_codec_keyword(sub) || (hd && is_hw_codec_keyword(dll))) {
                            out_s("   "); out_ws(sub);
                            if (hp) { out_s(" | prefix="); out_ws(pref); }
                            if (hd) { out_s(" | dll="); out_ws(dll); }
                            out_nl();
                        }
                        g_pRegClose(hkSub);
                    }
                }
                g_pRegClose(hkBi);
            }
        }

        /* F. DirectShow 注册的 Filter (HKCR\Filter) */
        {
            HKEY hkF;
            if (g_pRegOpen(HKEY_CLASSES_ROOT, L"Filter", 0, 0, &hkF) == ERROR_SUCCESS) {
                DWORD idx;
                out_s("[HW-DirectShow-Filters]"); out_nl();
                for (idx = 0; idx < 128; idx++) {
                    WCHAR clsid[64], fname[128];
                    DWORD cl_len = 64;
                    HKEY hkC;
                    if (g_pRegEnumK(hkF, idx, clsid, &cl_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                        break;
                    }
                    fname[0] = 0;
                    if (g_pRegOpen(hkF, clsid, 0, 0, &hkC) == ERROR_SUCCESS) {
                        reg_read_sz(hkC, L"", fname, 128);
                        g_pRegClose(hkC);
                    }
                    out_s("   "); out_ws(clsid);
                    if (fname[0]) { out_s(" = "); out_ws(fname); }
                    out_nl();
                }
                g_pRegClose(hkF);
            }
        }
    }

    /* G. 扫描 \Windows\*.dll 匹配硬件编解码/VPU/显示相关 DLL */
    pFindFirst = (PFN_FindFirstFileW)GetProcAddressW(core, L"FindFirstFileW");
    pFindNext  = (PFN_FindNextFileW)GetProcAddressW(core, L"FindNextFileW");
    pFindClose = (PFN_FindClose)GetProcAddressW(core, L"FindClose");
    if (pFindFirst && pFindNext && pFindClose) {
        WIN32_FIND_DATAW fd;
        HANDLE hf = pFindFirst(L"\\Windows\\*.dll", &fd);
        int matched = 0, total_dlls = 0;
        out_s("[HW-Windows-CodecDLLs]"); out_nl();
        if (hf != INVALID_HANDLE_VALUE) {
            do {
                total_dlls++;
                if (is_hw_codec_keyword(fd.cFileName)) {
                    matched++;
                    out_s("   "); out_ws(fd.cFileName);
                    out_s(" ("); out_u(fd.nFileSizeLow); out_s(" B)"); out_nl();
                }
            } while (pFindNext(hf, &fd) && matched < 160);
            pFindClose(hf);
        }
        out_s("   total \\Windows\\*.dll="); out_u((unsigned long)total_dlls);
        out_s(", matched="); out_u((unsigned long)matched); out_nl();
    }
    out_nl();
}

int WINAPI WinMainCRTStartup(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmd, int show) {
    HMODULE core;
    WCHAR dir[260], path[260];
    WCHAR *slash;
    int i, missing = 0, total = 0;
    HANDLE hf;
    DWORD written;
    PFN_GetVersionExW pVer;
    PFN_GlobalMemoryStatus pMem;
    PFN_GetSystemMetrics pMet;
    int adb_dll_ok = 0;
    (void)hInst; (void)hPrev; (void)cmd; (void)show;

    out_s("ZCarlink WinCE Self-Check + HW Codec X-Ray v" CHECK_VERSION "  (Author: EVOLZ)"); out_nl();
    out_s("======================================================================"); out_nl();

    core = LoadLibraryW(L"coredll.dll");
    if (!core) {
        MessageBoxW(NULL, L"coredll.dll not loadable?!", L"ZCarlink Check", MB_OK);
        return 1;
    }

    g_pRegOpen  = (PFN_RegOpenKeyExW)GetProcAddressW(core, L"RegOpenKeyExW");
    g_pRegClose = (PFN_RegCloseKey)GetProcAddressW(core, L"RegCloseKey");
    g_pRegEnumK = (PFN_RegEnumKeyExW)GetProcAddressW(core, L"RegEnumKeyExW");
    g_pRegEnumV = (PFN_RegEnumValueW)GetProcAddressW(core, L"RegEnumValueW");
    g_pRegQuery = (PFN_RegQueryValueExW)GetProcAddressW(core, L"RegQueryValueExW");

    GetModuleFileNameW(NULL, dir, 250);
    slash = wlast_slash(dir);
    if (slash) slash[1] = 0; else dir[0] = 0;

    /* 1. 系统信息 */
    pVer = (PFN_GetVersionExW)GetProcAddressW(core, L"GetVersionExW");
    if (pVer) {
        OSVERSIONINFOW vi;
        BYTE *b = (BYTE *)&vi;
        for (i = 0; i < (int)sizeof(vi); i++) b[i] = 0;
        vi.dwOSVersionInfoSize = sizeof(vi);
        if (pVer(&vi)) {
            out_s("[OS]     Windows CE "); out_u(vi.dwMajorVersion); out_s(".");
            out_u(vi.dwMinorVersion); out_s(" build "); out_u(vi.dwBuildNumber); out_nl();
        }
    }
    pMet = (PFN_GetSystemMetrics)GetProcAddressW(core, L"GetSystemMetrics");
    if (pMet) {
        out_s("[Screen] "); out_u((unsigned long)pMet(SM_CXSCREEN)); out_s(" x ");
        out_u((unsigned long)pMet(SM_CYSCREEN)); out_nl();
    }
    pMem = (PFN_GlobalMemoryStatus)GetProcAddressW(core, L"GlobalMemoryStatus");
    if (pMem) {
        MEMORYSTATUS ms;
        ms.dwLength = sizeof(ms);
        pMem(&ms);
        out_s("[RAM]    free "); out_u(ms.dwAvailPhys / 1024); out_s(" KB / total ");
        out_u(ms.dwTotalPhys / 1024); out_s(" KB"); out_nl();
    }
    out_nl();

    /* 2. 主程序静态导入函数逐个核对 */
    out_s("[Imports] Checking COREDLL exports required by ZCarlink_*.exe ..."); out_nl();
    for (i = 0; g_req_names[i]; i++) {
        total++;
        if (!GetProcAddressW(core, g_req_names[i])) {
            missing++;
            out_s("   MISSING: "); out_ws(g_req_names[i]); out_nl();
        }
    }
    out_s("   checked "); out_u((unsigned long)total); out_s(", missing ");
    out_u((unsigned long)missing); out_nl();
    out_nl();

    /* 3. 可选组件 */
    {
        HMODULE h = LoadLibraryW(L"ws2.dll");
        out_s("[Opt] ws2.dll (Wi-Fi edition only): "); out_s(h ? "present" : "absent"); out_nl();
        if (h) FreeLibrary(h);
        out_s("[Opt] waveOutOpen (car-side audio): ");
        out_s(GetProcAddressW(core, L"waveOutOpen") ? "present" : "absent (audio off, video OK)"); out_nl();
    }
    out_nl();

    /* 4. USB ADB 驱动 */
    wcopy(path, dir);
    {
        WCHAR *p = path; while (*p) p++;
        wcopy(p, L"adb_driver.dll");
    }
    adb_dll_ok = file_exists(path) || file_exists(L"\\Windows\\adb_driver.dll");
    out_s("[USB] adb_driver.dll next to exe: "); out_s(file_exists(path) ? "YES" : "no"); out_nl();
    out_s("[USB] \\Windows\\adb_driver.dll   : "); out_s(file_exists(L"\\Windows\\adb_driver.dll") ? "YES" : "no"); out_nl();

    if (g_pRegOpen && g_pRegClose) {
        HKEY hk;
        static const WCHAR *keys[] = {
            L"Drivers\\USB\\ClientDrivers\\ADB_Class",
            L"Drivers\\USB\\LoadClients\\Default\\Default\\255_66_1\\ADB_Class",
            L"Drivers\\USB\\LoadClients\\10007\\0\\Default\\ADB_Class",
            0
        };
        for (i = 0; keys[i]; i++) {
            LONG r = g_pRegOpen(HKEY_LOCAL_MACHINE, keys[i], 0, 0, &hk);
            out_s("[Reg] HKLM\\"); out_ws(keys[i]); out_s(" : ");
            out_s(r == ERROR_SUCCESS ? "OK" : "not yet (run ZCarlink once)"); out_nl();
            if (r == ERROR_SUCCESS) g_pRegClose(hk);
        }
    }
    {
        HANDLE h = CreateFileW(L"ADB1:", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        out_s("[USB] ADB1: device: ");
        if (h != INVALID_HANDLE_VALUE) {
            out_s("OPEN OK (phone ADB interface detected)");
            CloseHandle(h);
        } else {
            out_s("not present (plug phone with USB debugging ON, after ZCarlink registered driver)");
        }
        out_nl();
    }

    /* 5. 配置文件与主程序 */
    {
        WCHAR *p;
        wcopy(path, dir); p = path; while (*p) p++; wcopy(p, L"zcarlink.ini");
        out_s("[Cfg] zcarlink.ini: "); out_s(file_exists(path) ? "found" : "missing (defaults used)"); out_nl();
        wcopy(p, L"ZCarlink_USB.exe");
        out_s("[Exe] ZCarlink_USB.exe : "); out_s(file_exists(path) ? "found" : "-"); out_nl();
        wcopy(p, L"ZCarlink_WiFi.exe");
        out_s("[Exe] ZCarlink_WiFi.exe: "); out_s(file_exists(path) ? "found" : "-"); out_nl();
    }
    out_nl();

    /* 6. 硬件编解码 / VPU / DirectDraw / DirectShow 深度扫描 */
    probe_hw_xray(core);

    if (missing == 0) {
        out_s("RESULT: PASS - this head unit can load ZCarlink. ");
        out_s(adb_dll_ok ? "USB driver file OK." : "WARNING: copy adb_driver.dll next to the exe!");
    } else {
        out_s("RESULT: FAIL - ROM lacks the functions listed above. Send this file to the developer.");
    }
    out_nl();

    /* 写报告 */
    {
        WCHAR *p;
        wcopy(path, dir); p = path; while (*p) p++; wcopy(p, L"zcarlink_check.txt");
        hf = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            WriteFile(hf, g_out, (DWORD)g_pos, &written, NULL);
            CloseHandle(hf);
        }
    }

    {
        static WCHAR msg[512];
        int k = 0;
        const char *s1 = (missing == 0) ? "PASS: ZCarlink & HW Codec X-Ray Done.\n" :
                                          "FAIL: missing system functions!\n";
        while (*s1 && k < 500) msg[k++] = (WCHAR)*s1++;
        {
            const char *s2 = adb_dll_ok ? "adb_driver.dll: OK\n" : "adb_driver.dll: NOT FOUND\n";
            while (*s2 && k < 500) msg[k++] = (WCHAR)*s2++;
        }
        {
            const char *s3 = "HW Report saved: zcarlink_check.txt";
            while (*s3 && k < 510) msg[k++] = (WCHAR)*s3++;
        }
        msg[k] = 0;
        MessageBoxW(NULL, msg, L"ZCarlink Check v" CHECK_VERSIONW, MB_OK | (missing ? MB_ICONERROR : MB_ICONINFORMATION));
    }
    FreeLibrary(core);
    return missing ? 2 : 0;
}
