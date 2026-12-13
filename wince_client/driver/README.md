# ZCarlink Open-Source WinCE 6.0 USB ADB Driver (`adb_driver.dll`)

- **Version**: `1.0.2`
- **Author**: `EVOLZ`
- **License**: `MIT`
- **Target**: Windows CE 5.0 / 6.0 (ARMv4I, e.g. SiRF Atlas V)

## Overview

A clean-room, open-source WinCE USB Host Client + Stream Interface Driver (`ADB1:`) for Android ADB Bulk interfaces (`Class=0xFF`, `SubClass=0x42`, `Protocol=0x01`).

### Key Improvements Over Legacy Closed-Source Drivers
1. **Full-Duplex Lock Separation (`in_lock` / `out_lock`)**: `ADB_Read` and `ADB_Write` never block each other, eliminating 1000 ms touch-event stalls while waiting for idle USB read timeouts.
2. **Automatic ZLP (Zero-Length Packet) Termination**: When `ADB_Write` sends an exact multiple of `wMaxPacketSize` (512 B High-Speed / 64 B Full-Speed), the driver automatically follows up with a ZLP so Android `adbd` never hangs on packet boundaries.
3. **Dual Attach Modes**: Supports both interface-level (`Drivers\USB\LoadClients\Default\Default\255_66_1\ADB_Class`) and device-level (`<VID>\Default\Default\ADB_Class`) attachment.
4. **Safe Hot-Unplug Teardown**: Reference-counted `ADB_DEVICE` lifecycle with active Bulk URB abort on `USB_CLOSE_DEVICE`, preventing use-after-free crashes when unplugging the USB cable mid-transfer.
5. **Zero Proprietary WDK Dependency**: Direct `COREDLL` static binding (`ActivateDeviceEx` auto-resolves to `k.coredll.dll` in WinCE 6.0 kernel mode) + runtime `usbd.dll` install helper; statically imports **only `COREDLL`** with `ImageBase=0x10000000` and compile-time verified Microsoft WinCE `usbtypes.h`/`usbdi.h` struct offsets.

## Files

| File | Description |
| --- | --- |
| `ce_usb_ddk.h` | Clean-room WinCE 5.0/6.0 ARMv4I USBDI & Stream Driver ABI definitions |
| `adb_driver.def` | WinCE USBD (`USBInstallDriver`/`USBUnInstallDriver`/`USBDeviceAttach`) & Stream (`ADB_*`) export table |
| `adb_driver.c` | Full-duplex Bulk IN/OUT stream driver implementation |

## Build (CeGCC on WSL2 / Linux)

From `wince_client/`:

```bash
export PATH=/opt/mingw32ce/bin:$PATH
make -f Makefile.cegcc driver
python3 fix_wince6_pe.py build/adb_driver.dll
```

To build both the open-source driver and the WinCE clients (`ZCarlink_USB.exe`, `ZCarlink_WiFi.exe`, `ZCarlink_Check.exe`):

```bash
export PATH=/opt/mingw32ce/bin:$PATH
make -f Makefile.cegcc all
python3 fix_wince6_pe.py build/adb_driver.dll
python3 fix_wince6_pe.py build/ZCarlink_USB.exe
python3 fix_wince6_pe.py build/ZCarlink_WiFi.exe
python3 fix_wince6_pe.py build/ZCarlink_Check.exe
```

> **Note**: `fix_wince6_pe.py` automatically detects `IMAGE_FILE_DLL` (`0x2000`) and normalizes DLL headers to `Machine=0x01C2`, `Chars=0x2102` (preserving `.reloc`), `SubsysVer=5.0`, and exact `DD[1:IMP]` + `DD[12:IAT]`.

## Real-Car Verification

Verified on real **FLYAUDIO WinCE 6.0 (ARMv4I)** head unit (`fnCnt=172`, `DevInfo=32`, `Cfg=32`, `If=28`, Bulk `0x81`/`0x01`, `maxPkt=512`), including repeated hot-unplug / re-attach cycles and live Amap Auto / Spotify projection.

1. Copy `build/adb_driver.dll` (and `build/ZCarlink_USB.exe`) into the head-unit SD card folder (e.g. `SDMMC\Zlink\`), replacing any old `adb_driver.dll`.
2. Launch `ZCarlink_USB.exe` on the WinCE head unit and plug in the Android phone with USB Debugging enabled.
3. Check `zcarlink_boot.log` in the same folder:
   - `ADB: Updated \Windows\adb_driver.dll from local folder` (or `Copied`)
   - `ADB: Active ADB1: ...`
   - `ADB: CNXN authorized!`
4. Verify normal projection, smooth touch response, and hot-unplug / replug recovery.
