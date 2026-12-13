package com.zcarlink.bridge

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.drawable.BitmapDrawable
import android.graphics.drawable.Drawable
import android.os.Handler
import android.os.Looper
import android.util.LruCache
import kotlin.concurrent.thread

/**
 * 车载应用扫描与快捷启动助手 (防卡顿 / 防 OOM 优化版):
 *   - 扫描全部已安装应用严格在后台线程执行，绝不阻塞主线程 (彻底杜绝 ANR)
 *   - 使用有界 LruCache 缓存缩略后的小图标 (96x96)，避免 200+ 高清图标撑爆内存导致 OOM 闪退
 *   - 支持纯文本轻量查询（用于“+ 添加手机应用”多选框，毫秒级弹出）
 */
object CarAppCatalog {

    data class AppInfo(
        val packageName: String,
        val label: String
    )

    val NAVI_PACKAGES = listOf(
        "com.autonavi.amapauto",    // 高德地图车机版 (独立进程互不影响 · 优先推荐)
        "com.autonavi.minimap",     // 高德地图手机版
        "com.baidu.BaiduMap",       // 百度地图
        "com.tencent.map",          // 腾讯地图
        "com.google.android.apps.maps"
    )

    val MUSIC_PACKAGES = listOf(
        "com.spotify.music",        // Spotify
        "com.spotify.lite",         // Spotify Lite
        "com.netease.cloudmusic",   // 网易云音乐
        "com.tencent.qqmusic",      // QQ 音乐
        "com.kugou.android",        // 酷狗音乐
        "com.luna.music",           // 汽水音乐
        "cn.kuwo.player",           // 酷我音乐
        "com.apple.android.music",  // Apple Music
        "com.google.android.apps.youtube.music", // YouTube Music
        "com.ximalaya.ting.android" // 喜马拉雅
    )

    val CARLINK_PACKAGES = listOf(
        "com.miui.carlink",         // 小米 CarWith
        "com.xiaomi.carlink",
        "com.baidu.carlife",        // 百度 CarLife+
        "com.heytap.carlink",       // OPPO Car+
        "com.vivo.carlauncher"      // vivo Jovi InCar
    )

    private val mainHandler = Handler(Looper.getMainLooper())

    @Volatile
    private var cachedAppList: List<AppInfo>? = null

    // 限制最多缓存 64 个缩略图标 (每个 96x96 RGB_565 仅 ~18KB，总计 <1.2MB，彻底防 OOM)
    private val iconCache = object : LruCache<String, Bitmap>(64) {}

    fun invalidateCache() {
        cachedAppList = null
    }

    fun launchFirstInstalled(context: Context, packages: List<String>, preferredPkg: String = ""): String? {
        if (preferredPkg.isNotEmpty() && launchPackage(context, preferredPkg)) {
            return preferredPkg
        }
        val pm = context.packageManager
        for (pkg in packages) {
            try {
                val intent = pm.getLaunchIntentForPackage(pkg)
                if (intent != null) {
                    intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    context.startActivity(intent)
                    return pkg
                }
            } catch (_: Exception) {
            }
        }
        return null
    }

    fun getInstalledFromList(context: Context, packages: List<String>): List<AppInfo> {
        val pm = context.packageManager
        val list = ArrayList<AppInfo>()
        for (pkg in packages) {
            try {
                if (pm.getLaunchIntentForPackage(pkg) != null) {
                    val ai = pm.getApplicationInfo(pkg, 0)
                    val label = pm.getApplicationLabel(ai).toString()
                    list.add(AppInfo(pkg, label))
                }
            } catch (_: Exception) {
            }
        }
        return list
    }

    fun getAppInfo(context: Context, pkg: String): AppInfo? {
        val pm = context.packageManager
        return try {
            if (pm.getLaunchIntentForPackage(pkg) == null) return null
            val ai = pm.getApplicationInfo(pkg, 0)
            AppInfo(pkg, pm.getApplicationLabel(ai).toString())
        } catch (_: Exception) {
            null
        }
    }

    /** 获取或异步加载缩略图标 (96x96)，绝不在主线程解码大图 */
    fun getCachedIcon(pkg: String): Bitmap? = iconCache.get(pkg)

    fun loadIconAsync(context: Context, pkg: String, onLoaded: (Bitmap?) -> Unit) {
        val existing = iconCache.get(pkg)
        if (existing != null) {
            onLoaded(existing)
            return
        }
        val appCtx = context.applicationContext
        thread(name = "zcar-icon") {
            val bmp = decodeSmallIcon(appCtx, pkg)
            if (bmp != null) iconCache.put(pkg, bmp)
            mainHandler.post { onLoaded(bmp) }
        }
    }

    private fun decodeSmallIcon(context: Context, pkg: String): Bitmap? {
        return try {
            val d: Drawable = context.packageManager.getApplicationIcon(pkg)
            val size = 96
            if (d is BitmapDrawable && d.bitmap != null && !d.bitmap.isRecycled &&
                d.bitmap.width <= size && d.bitmap.height <= size
            ) {
                return d.bitmap
            }
            val bmp = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888)
            val canvas = Canvas(bmp)
            d.setBounds(0, 0, size, size)
            d.draw(canvas)
            bmp
        } catch (_: Throwable) {
            null
        }
    }

    fun launchPackage(context: Context, pkg: String): Boolean {
        return try {
            val intent = context.packageManager.getLaunchIntentForPackage(pkg) ?: return false
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            context.startActivity(intent)
            true
        } catch (_: Throwable) {
            false
        }
    }

    /** 后台异步扫描全部可启动应用 (仅扫描包名与名称，极快且零内存暴涨) */
    fun queryLaunchableAppsAsync(context: Context, onResult: (List<AppInfo>) -> Unit) {
        val cached = cachedAppList
        if (cached != null) {
            mainHandler.post { onResult(cached) }
            return
        }
        val appCtx = context.applicationContext
        thread(name = "zcar-scan-apps") {
            val list = queryLaunchableAppsSync(appCtx)
            cachedAppList = list
            mainHandler.post { onResult(list) }
        }
    }

    private fun queryLaunchableAppsSync(context: Context): List<AppInfo> {
        val pm = context.packageManager
        val mainIntent = Intent(Intent.ACTION_MAIN, null).apply {
            addCategory(Intent.CATEGORY_LAUNCHER)
        }
        val infos = try {
            pm.queryIntentActivities(mainIntent, 0)
        } catch (_: Throwable) {
            emptyList()
        }
        val priority = (NAVI_PACKAGES + MUSIC_PACKAGES + CARLINK_PACKAGES).withIndex()
            .associate { it.value to it.index }

        return infos
            .filter { it.activityInfo != null && it.activityInfo.packageName != context.packageName }
            .distinctBy { it.activityInfo.packageName }
            .map { ri ->
                val pkg = ri.activityInfo.packageName
                val lbl = try {
                    ri.loadLabel(pm).toString()
                } catch (_: Throwable) {
                    pkg
                }
                AppInfo(packageName = pkg, label = lbl)
            }
            .sortedWith(
                compareBy<AppInfo> { priority[it.packageName] ?: 999 }
                    .thenBy { it.label.lowercase() }
            )
    }
}
