import struct, sys

"""
WinCE 6.0 PE 加载器兼容性修复脚本 (针对 CeGCC 0.59.1 生成的 ARM 可执行文件与 DLL 驱动):
  将 CeGCC 默认 PE 头规范化为与 Visual Studio 2008 WinCE 6.0 (SiRF Atlas V)
  完全一致的格式:
    1. Machine: 0x01C0 -> 0x01C2 (ARMV4I / THUMB interworking)
    2. Characteristics:
       - EXE: 0x4707 -> 0x0103 (去除 UP_SYSTEM_ONLY/NET_RUN 等异常标志)
       - DLL: 保留 IMAGE_FILE_DLL (0x2000) 与 .reloc 重定位表 -> 0x2102
    3. SubsystemVersion: 3.0 -> 5.0 (兼容 WinCE 5.0/6.0 加载器，同时避免旧版 3.0 兼容层问题)
    4. Section Characteristics: 清除仅 COFF .obj 合法的对齐位 (0x00F00000)
    5. DataDirectory[12] (IAT): 填充精确的 IAT RVA 与 Size，解决 WinCE 6.0 内核拒绝加载问题
    6. 清零 PE CheckSum
"""

def fix_wince6_pe(path):
    data = bytearray(open(path, "rb").read())
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[e_lfanew:e_lfanew+4] == b"PE\x00\x00", "Not a PE file"

    # 1. FileHeader: Machine = 0x01C2 (ARMV4I)
    #    EXE -> 0x0103 (EXECUTABLE_IMAGE | 32BIT_MACHINE | RELOCS_STRIPPED)
    #    DLL -> 0x2102 (IMAGE_FILE_DLL | EXECUTABLE_IMAGE | 32BIT_MACHINE, keep .reloc!)
    mach, nsec, ts, sym, nsym, optsz, chars = struct.unpack_from("<HHIIIHH", data, e_lfanew + 4)
    is_dll = (chars & 0x2000) != 0
    new_chars = 0x2102 if is_dll else 0x0103
    struct.pack_into("<H", data, e_lfanew + 4, 0x01C2)
    struct.pack_into("<H", data, e_lfanew + 4 + 18, new_chars)

    # 2. OptionalHeader: SubsysVer = 5.0 (compatible with WinCE 5.0 & 6.0)
    opt_off = e_lfanew + 24
    struct.pack_into("<HH", data, opt_off + 48, 5, 0)

    # 3. Clean section characteristics (strip COFF 0x00F00000 align bits)
    sec_off = opt_off + optsz
    secs = []
    for i in range(nsec):
        so = sec_off + i * 40
        sn = bytes(data[so:so+8]).rstrip(b"\x00").decode("ascii", "ignore")
        vsz, vrva, rsz, rptr = struct.unpack_from("<IIII", data, so + 8)
        schar = struct.unpack_from("<I", data, so + 36)[0]
        new_schar = schar & ~0x00F00000
        struct.pack_into("<I", data, so + 36, new_schar)
        secs.append((sn, vrva, vsz, rptr, rsz))

    def rva2off(rva):
        for sn, vrva, vsz, rptr, rsz in secs:
            if vrva <= rva < vrva + max(vsz, rsz):
                return rptr + (rva - vrva)
        return None

    # 4. Compute exact Import Directory Size and IAT (DataDirectory[12]) from Import Directory FirstThunk
    imp_rva, imp_sz = struct.unpack_from("<II", data, opt_off + 96 + 8)
    iat_min = None
    iat_max = None
    num_dlls = 0
    if imp_rva:
        off = rva2off(imp_rva)
        while off is not None:
            ilt, _, _, nrva, ft = struct.unpack_from("<IIIII", data, off)
            if ilt == 0 and nrva == 0 and ft == 0:
                break
            num_dlls += 1
            ft_off = rva2off(ft)
            cur_rva = ft
            while ft_off is not None:
                val = struct.unpack_from("<I", data, ft_off)[0]
                cur_rva += 4
                ft_off += 4
                if val == 0:
                    break
            if iat_min is None or ft < iat_min:
                iat_min = ft
            if iat_max is None or cur_rva > iat_max:
                iat_max = cur_rva
            off += 20

    if num_dlls > 0:
        exact_imp_sz = (num_dlls + 1) * 20
        struct.pack_into("<II", data, opt_off + 96 + 8, imp_rva, exact_imp_sz)
        print(f"[PE-FIX] Set DD[1:IMP]  RVA=0x{imp_rva:X} Size=0x{exact_imp_sz:X} ({num_dlls} DLLs)")

    if iat_min is not None and iat_max is not None and iat_max > iat_min:
        struct.pack_into("<II", data, opt_off + 96 + 12 * 8, iat_min, iat_max - iat_min)
        print(f"[PE-FIX] Set DD[12:IAT] RVA=0x{iat_min:X} Size=0x{iat_max - iat_min:X}")

    # 5. Clear checksum (0 is standard for non-driver WinCE EXEs)
    struct.pack_into("<I", data, opt_off + 64, 0)

    open(path, "wb").write(data)
    kind = "DLL" if is_dll else "EXE"
    print(f"[PE-FIX] Normalized {kind} {path}: Machine=0x01C2 Chars=0x{new_chars:04X} SubsysVer=5.0 Sections={nsec}")

if __name__ == "__main__":
    fix_wince6_pe(sys.argv[1])
