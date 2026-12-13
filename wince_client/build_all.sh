#!/bin/bash
set -o pipefail
rm -rf /tmp/wince_client
cp -r "/mnt/d/Antigravity Files/新车机/wince_client" /tmp/wince_client
cd /tmp/wince_client || exit 1
export PATH=/opt/mingw32ce/bin:/usr/bin:/bin
make -f Makefile.cegcc clean >/dev/null
make -f Makefile.cegcc all 2>&1 | grep -vE "^arm-mingw32ce-gcc -Os|^mkdir"
rc=${PIPESTATUS[0]}
echo "MAKE_RC=$rc"
ls -l build/*.exe 2>/dev/null
for f in build/ZCarlink_WiFi.exe build/ZCarlink_USB.exe build/ZCarlink_Check.exe; do
  [ -f "$f" ] || continue
  echo "--- $f imports:"
  arm-mingw32ce-objdump -p "$f" | awk '/DLL Name:/{print "  DLL:",$3; f=1} f && NF==3 && $2 ~ /^[0-9]+$/ {n++} END{print "  funcs:",n}'
  arm-mingw32ce-objdump -p "$f" | grep -E "_fpreset|waveOut|WSAStartup" && echo "  !! forbidden import"
done
[ -f build/zcarlink_check_imports.h ] && echo "check list: $(grep -c 'L\"' build/zcarlink_check_imports.h) names"
mkdir -p "/mnt/d/Antigravity Files/新车机/wince_client/build"
cp build/*.exe build/zcarlink_check_imports.h "/mnt/d/Antigravity Files/新车机/wince_client/build/" 2>/dev/null
exit $rc
