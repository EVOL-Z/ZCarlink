---
name: Bug Report / 实车问题反馈
about: 提交车机端、开源 USB 驱动或手机端连接/显示问题
title: "[Bug] "
labels: bug
---

### 1. 设备信息
- **车机品牌/平台**：（例如：飞歌 SiRF Prima WinCE 6.0 / ARMv4I 800×480）
- **手机型号与系统**：（例如：小米 10 Pro / MIUI 14 / Android 13）
- **使用版本**：
  - 车机端：`ZCarlink_USB.exe` / `ZCarlink_WiFi.exe` `v___`
  - USB 驱动：`adb_driver.dll` `v___`
  - 手机端：`ZCarlink_v___.apk`

### 2. 问题描述
（请简述复现步骤与预期/实际现象）

### 3. 必附诊断日志（请从车机 SD 卡中提取）
- `zcarlink_boot.log`
- `adb_drv.log`（如涉及 USB ADB 连接问题）
- `zcarlink_check.txt`（可通过运行 `ZCarlink_Check.exe` 一键生成）
