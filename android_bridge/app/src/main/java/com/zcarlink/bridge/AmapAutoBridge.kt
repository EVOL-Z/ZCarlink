package com.zcarlink.bridge

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.Build
import android.os.SystemClock
import java.io.File

/**
 * 高德地图车机版 9.5.0 (com.autonavi.amapauto) 专属巡航/导航广播桥接器:
 *   - 监听高德车机版标准广播 AUTONAVI_STANDARD_BROADCAST_SEND (KEY_TYPE 10001 / 10019 / 10030)
 *   - 监听高德车机版 9.5.0 巡航小组件广播 (路名 / 电子眼 / GPS / 实时地图截图)
 *   - 将真实车速、当前道路名、电子眼限速、导航下路口距离与剩余时间实时同步至 ZCarlink+ 分屏首页
 */
object AmapAutoBridge {

    const val PKG_AMAP_AUTO = "com.autonavi.amapauto"
    const val MAIN_ACTIVITY_AMAP_AUTO = "com.autonavi.auto.MainMapActivity"

    const val ACTION_AMAP_SEND = "AUTONAVI_STANDARD_BROADCAST_SEND"
    const val ACTION_AMAP_RECV = "AUTONAVI_STANDARD_BROADCAST_RECV"

    private const val ACTION_WIDGET_ROAD = "com.autonavi.amapauto.AUTO_WIDGET_UPDATE_ROAD_NAME_INFO"
    private const val ACTION_WIDGET_CAMERA = "com.autonavi.amapauto.AUTO_WIDGET_UPDATE_CAMERA_INFO"
    private const val ACTION_WIDGET_GPS = "com.autonavi.amapauto.AUTO_WIDGET_UPDATE_GPS_INFO"
    private const val ACTION_WIDGET_BITMAP = "autonavi.action.BITMAP_UPDATE"
    private const val ACTION_WIDGET_DISPLAY = "com.autonavi.amapauto.AUTO_WIDGET_BITMAP_DISPLAY"

    data class CruiseSnapshot(
        val active: Boolean = false,
        val isNavigating: Boolean = false,
        val isCruising: Boolean = false,
        val speedKmh: Int = 0,
        val currentRoad: String = "",
        val nextRoad: String = "",
        val segRemainMeters: Int = 0,
        val routeRemainMeters: Int = 0,
        val routeRemainSec: Int = 0,
        val turnIcon: Int = 0,
        val cameraDist: Int = 0,
        val cameraSpeed: Int = 0,
        val mapBitmap: Bitmap? = null,
        val lastUpdateMs: Long = 0L
    )

    @Volatile
    var snapshot: CruiseSnapshot = CruiseSnapshot()
        private set

    @Volatile
    private var registered = false

    @Volatile
    private var listener: (() -> Unit)? = null

    @Volatile
    private var exitListener: (() -> Unit)? = null

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent == null) return
            try {
                handleIntent(intent)
            } catch (_: Throwable) {
            }
        }
    }

    fun start(context: Context, onChanged: (() -> Unit)? = null, onExited: (() -> Unit)? = null) {
        listener = onChanged
        exitListener = onExited
        if (!registered) {
            val filter = IntentFilter().apply {
                addAction(ACTION_AMAP_SEND)
                addAction(ACTION_WIDGET_ROAD)
                addAction(ACTION_WIDGET_CAMERA)
                addAction(ACTION_WIDGET_GPS)
                addAction(ACTION_WIDGET_BITMAP)
                addAction(ACTION_WIDGET_DISPLAY)
            }
            try {
                val appCtx = context.applicationContext
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    appCtx.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED)
                } else {
                    appCtx.registerReceiver(receiver, filter)
                }
                registered = true
            } catch (_: Throwable) {
            }
        }
        requestStatusSync(context)
    }

    fun stop(context: Context) {
        listener = null
        exitListener = null
        if (registered) {
            try {
                context.applicationContext.unregisterReceiver(receiver)
            } catch (_: Throwable) {
            }
            registered = false
        }
    }

    /** 向高德车机版请求同步当前状态，并开启后台巡航播报 */
    fun requestStatusSync(context: Context) {
        try {
            val i = Intent(ACTION_AMAP_RECV).apply {
                setPackage(PKG_AMAP_AUTO)
                putExtra("KEY_TYPE", 10019)
            }
            context.sendBroadcast(i)
        } catch (_: Throwable) {
        }
    }

    /** 通知高德车机版切换深色夜间地图主题以匹配分屏暗夜风格 */
    fun requestNightMode(context: Context) {
        try {
            val i = Intent(ACTION_AMAP_RECV).apply {
                setPackage(PKG_AMAP_AUTO)
                putExtra("KEY_TYPE", 10048)
                putExtra("EXTRA_DAY_NIGHT_MODE", 2) // 2 = 夜间模式
            }
            context.sendBroadcast(i)
        } catch (_: Throwable) {
        }
    }

    private fun handleIntent(intent: Intent) {
        val action = intent.action ?: return
        val now = SystemClock.elapsedRealtime()
        var cur = snapshot

        when (action) {
            ACTION_AMAP_SEND -> {
                val keyType = intent.getIntExtra("KEY_TYPE", -1)
                when (keyType) {
                    10001 -> {
                        // 标准引导/巡航 TBT 实时信息
                        val speed = readIntExtra(intent, "CUR_SPEED", cur.speedKmh).coerceIn(0, 299)
                        val curRoad = intent.getStringExtra("CUR_ROAD_NAME")?.trim().orEmpty()
                        val nextRoad = intent.getStringExtra("NEXT_ROAD_NAME")?.trim().orEmpty()
                        val segDis = readIntExtra(intent, "SEG_REMAIN_DIS", 0).coerceAtLeast(0)
                        val routeDis = readIntExtra(intent, "ROUTE_REMAIN_DIS", 0).coerceAtLeast(0)
                        val routeTime = readIntExtra(intent, "ROUTE_REMAIN_TIME", 0).coerceAtLeast(0)
                        val icon = readIntExtra(intent, "ICON", 0)
                        val camDist = readIntExtra(intent, "CAMERA_DIST", 0).coerceAtLeast(0)
                        val camSpd = readIntExtra(intent, "CAMERA_SPEED", 0).coerceAtLeast(0)
                        val isNavi = routeDis > 0 || nextRoad.isNotEmpty()
                        cur = cur.copy(
                            active = true,
                            isNavigating = isNavi,
                            isCruising = !isNavi,
                            speedKmh = speed,
                            currentRoad = if (curRoad.isNotEmpty()) curRoad else cur.currentRoad,
                            nextRoad = nextRoad,
                            segRemainMeters = segDis,
                            routeRemainMeters = routeDis,
                            routeRemainSec = routeTime,
                            turnIcon = icon,
                            cameraDist = camDist,
                            cameraSpeed = camSpd,
                            lastUpdateMs = now
                        )
                    }
                    10019 -> {
                        // 高德车机运行状态变更 (8=开始导航 9=结束导航 10=模拟导航 11=停模拟 24=进入巡航 25=退出巡航)
                        val st = readIntExtra(intent, "EXTRA_STATE", -1)
                        cur = when (st) {
                            8, 10 -> cur.copy(active = true, isNavigating = true, isCruising = false, lastUpdateMs = now)
                            9, 11, 12 -> cur.copy(
                                active = true, isNavigating = false, isCruising = true,
                                nextRoad = "", segRemainMeters = 0, routeRemainMeters = 0, routeRemainSec = 0,
                                lastUpdateMs = now
                            )
                            24 -> cur.copy(active = true, isNavigating = false, isCruising = true, lastUpdateMs = now)
                            25 -> cur.copy(isCruising = false, lastUpdateMs = now)
                            2, 4 -> {
                                cur = cur.copy(active = false, isNavigating = false, isCruising = false, lastUpdateMs = now)
                                snapshot = cur
                                exitListener?.invoke()
                                cur
                            }
                            else -> cur.copy(active = true, lastUpdateMs = now)
                        }
                    }
                    10030 -> {
                        // 巡航路名/电子眼广播
                        val speed = readIntExtra(intent, "CUR_SPEED", cur.speedKmh).coerceIn(0, 299)
                        val curRoad = intent.getStringExtra("CUR_ROAD_NAME")?.trim().orEmpty()
                        val camDist = readIntExtra(intent, "CAMERA_DIST", 0).coerceAtLeast(0)
                        val camSpd = readIntExtra(intent, "CAMERA_SPEED", 0).coerceAtLeast(0)
                        cur = cur.copy(
                            active = true,
                            isCruising = !cur.isNavigating,
                            speedKmh = speed,
                            currentRoad = if (curRoad.isNotEmpty()) curRoad else cur.currentRoad,
                            cameraDist = camDist,
                            cameraSpeed = camSpd,
                            lastUpdateMs = now
                        )
                    }
                    else -> {
                        // 兜底提取通用字段 (如 9.5.0 截图路径 / 车速 / 路名)
                        val shotPath = intent.getStringExtra("EXTRA_SCREENSHOT_PATH")
                        val bmp = if (!shotPath.isNullOrBlank()) decodeSmallMapBitmap(shotPath) else null
                        val curRoad = intent.getStringExtra("CUR_ROAD_NAME")?.trim().orEmpty()
                        val speed = readIntExtra(intent, "CUR_SPEED", -1)
                        if (bmp != null || curRoad.isNotEmpty() || speed >= 0) {
                            cur = cur.copy(
                                active = true,
                                speedKmh = if (speed >= 0) speed.coerceIn(0, 299) else cur.speedKmh,
                                currentRoad = if (curRoad.isNotEmpty()) curRoad else cur.currentRoad,
                                mapBitmap = bmp ?: cur.mapBitmap,
                                lastUpdateMs = now
                            )
                        }
                    }
                }
            }
            ACTION_WIDGET_ROAD -> {
                val r = intent.getStringExtra("CUR_ROAD_NAME")
                    ?: intent.getStringExtra("roadName")
                    ?: intent.getStringExtra("EXTRA_ROAD_NAME")
                if (!r.isNullOrBlank()) {
                    cur = cur.copy(active = true, isCruising = !cur.isNavigating, currentRoad = r.trim(), lastUpdateMs = now)
                }
            }
            ACTION_WIDGET_CAMERA -> {
                val camDist = readIntExtra(intent, "CAMERA_DIST", cur.cameraDist).coerceAtLeast(0)
                val camSpd = readIntExtra(intent, "CAMERA_SPEED", cur.cameraSpeed).coerceAtLeast(0)
                cur = cur.copy(active = true, cameraDist = camDist, cameraSpeed = camSpd, lastUpdateMs = now)
            }
            ACTION_WIDGET_GPS -> {
                val spd = readIntExtra(intent, "CUR_SPEED", -1)
                if (spd >= 0) {
                    cur = cur.copy(active = true, speedKmh = spd.coerceIn(0, 299), lastUpdateMs = now)
                }
            }
            ACTION_WIDGET_BITMAP, ACTION_WIDGET_DISPLAY -> {
                val path = intent.getStringExtra("EXTRA_SCREENSHOT_PATH")
                    ?: intent.getStringExtra("bitmap_path")
                val bmp = if (!path.isNullOrBlank()) decodeSmallMapBitmap(path) else null
                if (bmp != null) {
                    cur = cur.copy(active = true, mapBitmap = bmp, lastUpdateMs = now)
                }
            }
        }

        snapshot = cur
        listener?.invoke()
    }

    private fun readIntExtra(intent: Intent, key: String, def: Int): Int {
        val extras = intent.extras ?: return def
        val v = extras.get(key) ?: return def
        return when (v) {
            is Int -> v
            is Long -> v.toInt()
            is Float -> v.toInt()
            is Double -> v.toInt()
            is String -> v.toIntOrNull() ?: def
            else -> def
        }
    }

    private fun decodeSmallMapBitmap(path: String): Bitmap? {
        return try {
            val f = File(path)
            if (!f.exists() || !f.canRead() || f.length() <= 0L) return null
            val opts = BitmapFactory.Options().apply {
                inPreferredConfig = Bitmap.Config.RGB_565
                inSampleSize = 2
            }
            BitmapFactory.decodeFile(path, opts)
        } catch (_: Throwable) {
            null
        }
    }

    fun formatTurnLabel(icon: Int): String = when (icon) {
        2 -> "左转"
        3 -> "右转"
        4 -> "左前方"
        5 -> "右前方"
        6 -> "左后方"
        7 -> "右后方"
        8 -> "掉头"
        9 -> "直行"
        11, 12 -> "进环岛"
        15 -> "到达目的地"
        else -> "前方"
    }

    fun formatDistance(meters: Int): String {
        if (meters <= 0) return ""
        return if (meters >= 1000) {
            String.format("%.1f 公里", meters / 1000f)
        } else {
            "${meters} 米"
        }
    }

    fun formatRemainTime(sec: Int): String {
        if (sec <= 0) return ""
        val mins = (sec + 30) / 60
        return if (mins >= 60) "${mins / 60}小时${mins % 60}分" else "${mins.coerceAtLeast(1)}分钟"
    }
}
