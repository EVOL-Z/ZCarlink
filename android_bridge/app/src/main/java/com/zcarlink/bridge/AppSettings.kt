package com.zcarlink.bridge

import android.content.Context
import android.content.SharedPreferences

/**
 * 全局设置持久化中心 (SharedPreferences)
 * 所有设置项均真实作用于投屏服务、UI 布局与 USB 自动发现逻辑。
 */
class AppSettings(context: Context) {

    private val prefs: SharedPreferences =
        context.getSharedPreferences("zcarlink_prefs", Context.MODE_PRIVATE)

    companion object {
        const val RES_AUTO = "auto"
        const val RES_800x480 = "800x480"
        const val RES_640x360 = "640x360"
        const val RES_1024x600 = "1024x600"

        const val THEME_DARK = "dark"
        const val THEME_LIGHT = "light"

        const val DOCK_LEFT = "left"
        const val DOCK_RIGHT = "right"
    }

    var lastHost: String
        get() = prefs.getString("last_host", "192.168.43.100") ?: "192.168.43.100"
        set(v) = prefs.edit().putString("last_host", v.trim()).apply()

    var lastPort: Int
        get() = prefs.getInt("last_port", 52888)
        set(v) = prefs.edit().putInt("last_port", v.coerceIn(1024, 65535)).apply()

    /** 分辨率预设: auto / 800x480 / 640x360 / 1024x600 */
    var resolutionPreset: String
        get() = prefs.getString("res_preset", RES_AUTO) ?: RES_AUTO
        set(v) = prefs.edit().putString("res_preset", v).apply()

    /** 目标帧率: 20 / 30 / 45 / 60 */
    var maxFps: Int
        get() = prefs.getInt("max_fps", 30)
        set(v) = prefs.edit().putInt("max_fps", v.coerceIn(10, 60)).apply()

    /** 主题风格: dark / light */
    var themeMode: String
        get() = prefs.getString("theme_mode", THEME_DARK) ?: THEME_DARK
        set(v) = prefs.edit().putString("theme_mode", v).apply()

    /** Dock 栏停靠位置: left / right */
    var dockSide: String
        get() = prefs.getString("dock_side", DOCK_LEFT) ?: DOCK_LEFT
        set(v) = prefs.edit().putString("dock_side", v).apply()

    /** 插上 USB 线时是否自动启动独立车机连接 */
    var autoUsbConnect: Boolean
        get() = prefs.getBoolean("auto_usb_connect", false)
        set(v) = prefs.edit().putBoolean("auto_usb_connect", v).apply()

    /** 插上 USB 线时是否自动弹窗提示 (v2.3.0 起默认关闭，采用无弹窗直选页) */
    var autoUsbPrompt: Boolean
        get() = prefs.getBoolean("auto_usb_prompt", false)
        set(v) = prefs.edit().putBoolean("auto_usb_prompt", v).apply()

    /** 启动 App 时是否自动搜索局域网车机 */
    var autoDiscoverOnStart: Boolean
        get() = prefs.getBoolean("auto_discover_start", true)
        set(v) = prefs.edit().putBoolean("auto_discover_start", v).apply()

    /** 投屏期间保持手机屏幕常亮 */
    var keepScreenOn: Boolean
        get() = prefs.getBoolean("keep_screen_on", true)
        set(v) = prefs.edit().putBoolean("keep_screen_on", v).apply()

    /** 独立车机模式 (虚拟屏 CarPlay 桌面，与手机主屏互不影响) */
    var independentCarMode: Boolean
        get() = prefs.getBoolean("independent_car_mode", true)
        set(v) = prefs.edit().putBoolean("independent_car_mode", v).apply()

    /** 息屏保活开关 (WakeLock + WifiLock + 定时心跳，息屏不断连、亮屏秒续传) */
    var screenOffKeepAlive: Boolean
        get() = prefs.getBoolean("screen_off_keep_alive", true)
        set(v) = prefs.edit().putBoolean("screen_off_keep_alive", v).apply()

    /** 连接独立车机后是否自动进入手机 OLED 纯黑省电熄屏模式 (车机高德车机版全程保持原生运行) */
    var autoBlackScreen: Boolean
        get() = prefs.getBoolean("auto_black_screen", false)
        set(v) = prefs.edit().putBoolean("auto_black_screen", v).apply()

    /** 硬件 H.264 视频编码 (仅当车机端宣告支持硬件解码时自动启用，否则无缝走无损 Tile-RLE/MJPEG) */
    var hwVideoEncode: Boolean
        get() = prefs.getBoolean("hw_video_encode", true)
        set(v) = prefs.edit().putBoolean("hw_video_encode", v).apply()

    /** 记录当前是否处于用户主动开启的独立车机互联会话 (用于手机开相机触发 LMKD 杀进程后系统自动秒恢复) */
    var activeIndependentSession: Boolean
        get() = prefs.getBoolean("active_indep_session", false)
        set(v) = prefs.edit().putBoolean("active_indep_session", v).apply()

    /** 是否启用 CarLife/CarWith 兼容提示 */
    var carWithHintEnabled: Boolean
        get() = prefs.getBoolean("carwith_hint", true)
        set(v) = prefs.edit().putBoolean("carwith_hint", v).apply()

    /** 用户手动添加到车载桌面的手机应用包名列表 (逗号分隔保序存储) */
    var pinnedApps: List<String>
        get() {
            val raw = prefs.getString("pinned_apps", "") ?: ""
            if (raw.isBlank()) return emptyList()
            return raw.split(",").map { it.trim() }.filter { it.isNotEmpty() }.distinct()
        }
        set(list) {
            prefs.edit().putString("pinned_apps", list.distinct().joinToString(",")).apply()
        }

    /** 默认车载音乐 App 包名 (空字符串表示自动匹配) */
    var preferredMusicPackage: String
        get() = prefs.getString("pref_music_pkg", "") ?: ""
        set(v) = prefs.edit().putString("pref_music_pkg", v.trim()).apply()

    /** 默认车载导航 App 包名 (空字符串表示自动匹配) */
    var preferredNaviPackage: String
        get() = prefs.getString("pref_navi_pkg", "") ?: ""
        set(v) = prefs.edit().putString("pref_navi_pkg", v.trim()).apply()

    /** 将分辨率预设解析为 (width, height)，返回 null 表示跟随车机 HELLO_ACK 协商值 */
    fun resolveOverrideResolution(): Pair<Int, Int>? = when (resolutionPreset) {
        RES_800x480 -> 800 to 480
        RES_640x360 -> 640 to 360
        RES_1024x600 -> 1024 to 600
        else -> null
    }
}
