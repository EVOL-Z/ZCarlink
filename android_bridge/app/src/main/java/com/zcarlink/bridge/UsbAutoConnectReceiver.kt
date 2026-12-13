package com.zcarlink.bridge

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager

/**
 * 插入 USB 数据线自动连接接收器:
 *   - 仅当用户在 App 中开启「插入 USB 自动连接」开关时生效
 *   - 自动区分 USB 数据口 (BATTERY_PLUGGED_USB) 与普通墙插充电器 (AC)，避免充电时误启动
 *   - 自动拉起独立车机模式 (无需录屏弹窗，免 Root)
 */
class UsbAutoConnectReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context?, intent: Intent?) {
        if (context == null || intent == null) return
        val settings = AppSettings(context)
        if (!settings.autoUsbConnect) return
        if (ProjectionService.isRunning) return

        val action = intent.action ?: return
        val isUsbData = when (action) {
            "android.hardware.usb.action.USB_STATE" -> intent.getBooleanExtra("connected", false)
            Intent.ACTION_POWER_CONNECTED -> {
                val bat = try {
                    context.applicationContext.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
                } catch (_: Throwable) { null }
                val plugged = bat?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0
                (plugged and BatteryManager.BATTERY_PLUGGED_USB) != 0
            }
            else -> false
        }

        if (!isUsbData) return

        try {
            val svc = Intent(context, ProjectionService::class.java).apply {
                putExtra(ProjectionService.EXTRA_INDEPENDENT, true)
                putExtra(ProjectionService.EXTRA_MODE, ProjectionService.MODE_USB_ADB)
                putExtra(ProjectionService.EXTRA_HOST, settings.lastHost)
                putExtra(ProjectionService.EXTRA_PORT, settings.lastPort)
            }
            context.startForegroundService(svc)
        } catch (_: Throwable) {
        }
    }
}
