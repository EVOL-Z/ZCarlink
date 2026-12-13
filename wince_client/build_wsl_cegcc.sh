#!/usr/bin/env bash
set -euo pipefail

# ============================================================================
# WSL / Linux 下交叉编译 ZCarlink WinCE 6.0 (ARMv4I) 一键脚本
# ============================================================================

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

if command -v arm-mingw32ce-gcc >/dev/null 2>&1; then
    echo "[OK] Found arm-mingw32ce-gcc: $(command -v arm-mingw32ce-gcc)"
    make -f Makefile.cegcc clean
    make -f Makefile.cegcc
    cp -f ../config/zcarlink.ini build/zcarlink.ini
    echo "[DONE] Output ready in: $SCRIPT_DIR/build/"
    exit 0
fi

echo "[INFO] arm-mingw32ce-gcc not found in PATH."
echo "请任选以下方式安装 CeGCC (arm-mingw32ce) 交叉编译链:"
echo "  1. 下载预编译 CeGCC (arm-mingw32ce) 到 /opt/mingw32ce 并将 /opt/mingw32ce/bin 加入 PATH"
echo "     参考项目: https://github.com/MaxKellermann/cegcc-build"
echo "  2. 或在 Windows 上使用 Visual Studio 2008 + Windows CE 6.0 SDK 打开 ZCarlink.vcproj 直接编译。"
exit 1
