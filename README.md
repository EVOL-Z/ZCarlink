<img width="1280" height="1280" alt="47c55498f0fa2b97200c0d5c8e7a8944" src="https://github.com/user-attachments/assets/45dd2ae0-a0eb-4813-9a7e-0709a83fc963" />
# ZCarlink+ — WinCE 6.0 独立驾驶舱 & 纯 USB/多协议车机互联系统

**Author**: `EVOLZ` | **License**: [MIT](LICENSE)  
**Latest Versions**: WinCE 车机端 `v2.19.2` · 开源 USB ADB 驱动 `v1.0.2` · Android 手机端 `v2.20.0`

专为 **Windows CE 6.0 (ARMv4I)** 老旧车机（64MB~128MB 内存，800×480 等分辨率）打造的新一代车机互联方案。支持 **免 Root 独立车机驾驶舱（手机与车机互不影响）**、**纯开源 WinCE USB ADB 驱动**、**Wi-Fi / USB / 蓝牙** 多通道连接，兼容 **Android 10~17（纯 64 位 `arm64-v8a` 旗舰机型）**。

> 📖 **完整车主上手指南**：请参阅 [使用教程.md](使用教程.md)（或纯文本版 [使用教程.txt](使用教程.txt)）  
> 🔌 **开源 USB 驱动技术文档**：请参阅 [wince_client/driver/README.md](wince_client/driver/README.md)

---

## 一、核心特性

1. **完全开源自研 WinCE 6.0 USB ADB 驱动 (`adb_driver.dll` v1.0.2)**
   - 基于公开 Microsoft WinCE USBDI/Stream Driver 规范从零编写，仅静态依赖 `COREDLL`，彻底摆脱第三方闭源驱动。
   - **全双工读写锁分离**：`ADB_Read` 与 `ADB_Write` 互不阻塞，消除传统驱动 1000ms 触控卡顿。
   - **自动 ZLP 零长度包**：精准处理 512B/64B 边界，杜绝 `adbd` 挂起；支持单/多实例热插拔与免重启覆盖更新。
   - 已在 **飞歌 (FLYAUDIO) SiRF Prima WinCE 6.0** 实车验证通过。
2. **类 CarPlay 独立车机驾驶舱（无 Root 互不影响）**
   - 车机端自带类 CarPlay 矢量圆角侧边栏（小房子主页、导航、音乐、应用抽屉、返回、设置、退出二次确认），左上角实时同步手机电量与双卡信号。
   - 独立离屏渲染高德地图车机版巡航卡片、实时天气、无 Root 音乐媒体控制（歌名/歌手/专辑封面/进度/音量），手机可黑屏省电或正常干别的事。
3. **100% 无损 Tile-RLE + 自适应高画质混合编码**
   - 局部画面变化直接走 100% 无损 16-bit RGB565 Tile-RLE，文字/路名点对点锐利无毛边；大面积动态滑动自动切高画质 MJPEG（Q86~Q94）并在静止 120ms 后可中断分片无损锐化。
   - 支持**通用多级硬件解码探测**（`ce_decoder.dll` 插件 / DMO / DirectShow）与 **飞歌专属 DDI 2D RGB565 极速直出**。
4. **低内存与稳定性专项优化**
   - WinCE 端纯原生 Win32 C 编写，静态 `VirtualAlloc` 视频缓冲池（512 KB），严禁 UPX 加壳保留按需分页，峰值物理内存仅 ~2 MB。
   - Android 端内置无权限 `CameraManager.AvailabilityCallback` 与 `CONNECTED_DEVICE | LOCATION` 前台服务保护，打开小米/高像素相机拍照不掉线、不卡“照片一直在处理”。

---

## 二、目录结构

```text
.
├── LICENSE                              # MIT 开源协议 (Copyright EVOLZ)
├── README.md                            # 项目总览与编译指南
├── 使用教程.md / 使用教程.txt            # 车机端与手机端详细使用教程
├── config/
│   └── zcarlink.ini                     # 车机默认配置文件
├── wince_client/                        # WinCE 6.0 (ARMv4I) 纯 C 车机端与驱动
│   ├── Makefile.cegcc                   # CeGCC 交叉编译 (WiFi版 / 纯USB版 / 自检 / 驱动)
│   ├── fix_wince6_pe.py                 # WinCE 6.0 PE 头规整脚本 (Machine=0x01C2 / IAT)
│   ├── driver/                          # 开源 WinCE 6.0 USB ADB 流驱动 (adb_driver.dll)
│   │   ├── ce_usb_ddk.h
│   │   ├── adb_driver.c
│   │   ├── adb_driver.def
│   │   └── README.md
│   ├── include/                         # 协议、渲染、硬件解码、RSA-2048 ADB 认证头文件
│   ├── src/                             # 传输层、CEBridge/CarLife/ICCOA 协议栈、矢量 UI
│   └── tools/zcarlink_check.c           # 车机环境与硬件能力自检工具 (ZCarlink_Check.exe)
└── android_bridge/                      # Android 10~17 (API 29~34+, 纯 64 位) 手机端
    └── app/src/main/java/com/zcarlink/bridge/
        ├── MainActivity.kt              # 极简连接主页、设置与关于页
        ├── ProjectionService.kt         # 独立驾驶舱 + MediaProjection 双模前台服务
        ├── CarPlayPresentation.kt       # 离屏驾驶舱画布 (巡航/天气/音乐/应用)
        ├── ProtocolClient.kt            # CEBridge 协议客户端 (Tile-RLE / MJPEG / H.264)
        ├── TouchAccessibilityService.kt # 独立 :a11y 进程无 Root 触控反控
        └── ...
```

---

## 三、编译指南

### 1. 编译 WinCE 6.0 车机端与开源驱动（WSL2 / Linux + CeGCC）

需要 `arm-mingw32ce-gcc` 工具链与 Python 3：

```bash
export PATH=/opt/mingw32ce/bin:$PATH
cd wince_client
make -f Makefile.cegcc all
python3 fix_wince6_pe.py build/adb_driver.dll
python3 fix_wince6_pe.py build/ZCarlink_USB.exe
python3 fix_wince6_pe.py build/ZCarlink_WiFi.exe
python3 fix_wince6_pe.py build/ZCarlink_Check.exe
```

> **重要提示**：
> - 严禁对生成的 `.exe` / `.dll` 使用 UPX 加壳，否则会破坏 WinCE 6.0 按需分页导致 OOM。
> - `wince_client/include/adb_rsa_key.h` 包含用于车机端免弹窗自动 ADB 认证的示例 RSA-2048 密钥，二次分发或商业部署建议重新生成替换。

### 2. 编译 Android 手机端 APK

使用 **Android Studio** 打开 `android_bridge/` 目录，或直接运行 Gradle：

```bash
cd android_bridge
./gradlew assembleDebug
```

输出产物位于 `android_bridge/app/build/outputs/apk/debug/ZCarlink_v2.20.0.apk`。

---

## 四、实车部署（普通车主请直接下载 Releases 成品）

1. **纯 USB 车机（推荐，含飞歌等无 Wi-Fi WinCE 6 车机）**：将 `ZCarlink_USB.exe`、`adb_driver.dll`、`ZCarlink_Check.exe`（及可选 `zcarlink.ini`）放入车机 SD 卡同一目录（如 `\SDMEM\Zlink\`）。
2. **带 Wi-Fi 车机**：将 `ZCarlink_WiFi.exe`、`adb_driver.dll`、`ZCarlink_Check.exe` 放入车机 SD 卡同一目录。
3. **手机端**：安装 `ZCarlink_v2.20.0.apk`，打开开发者选项中的「USB 调试」，连线后点击允许 USB 调试即可。

---

## 五、免责声明

本项目仅供学习、研究与个人车载硬件改造交流使用。**驾驶过程中请严格遵守交通法规，切勿分心操作手机或车机屏幕**；因违规驾驶或自行刷机/改线导致的任何损失由使用者自行承担。

## 赞赏支持

如果觉得对你有帮助，可以给作者 EVOLZ 赏杯奶茶 ☕：

<details>
<summary>点击展开微信 / 支付宝赞赏码</summary>

<p align="center">
  <img src="https://github.com/user-attachments/assets/87f0ac19-c568-483b-b518-f71d31b5a3a0" alt="微信/支付宝赞赏码" width="1280" height="1280" />
</p>


