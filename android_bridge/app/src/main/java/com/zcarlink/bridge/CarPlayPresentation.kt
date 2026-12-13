package com.zcarlink.bridge

import android.Manifest
import android.annotation.SuppressLint
import android.app.ActivityOptions
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.location.Geocoder
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.TextUtils
import android.util.LruCache
import android.util.TypedValue
import android.view.Display
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.nio.ShortBuffer
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.ln
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.math.tan

/**
 * 离屏直绘车机驾驶舱 (v2.7.0):
 *   - 完全绕过 Android Presentation 窗口与 SystemUI 锁屏覆盖层 (19:56 锁屏灰屏永不出现!)
 *   - 1:1 像素级离屏 Canvas 渲染 + 100% 无损 Tile-RLE 传输，清晰度对齐原车原生桌面
 *   - 手机锁屏息屏后依然持续运行 GPS 巡航车速/航向罗盘/路名、行程里程与音乐切歌控制
 *   - 曜石深黑高对比配色，无毛玻璃、零冗余字样
 */
class CarPlayPresentation(
    private val outerContext: Context,
    private val widthPx: Int,
    private val heightPx: Int,
    private val onLaunchAppOnCarDisplay: (pkg: String, label: String) -> Unit,
    private val onStatusBanner: (String) -> Unit,
    private val onFrameDirty: () -> Unit
) {

    private val context: Context = outerContext
    private val mainHandler = Handler(Looper.getMainLooper())
    // 按车机自适应分辨率等比缩放 (736x480 基准严格 1.00x 点对点，小屏 480x272 或大屏 1024x600 自动适配零裁切)
    private val uiScale: Float = minOf(widthPx / 736f, heightPx / 480f).coerceIn(0.60f, 1.35f)
    private fun sc(px736: Int): Int = (px736 * uiScale).roundToInt().coerceAtLeast(1)
    private var touchDownX = 0f
    private var touchDownY = 0f

    private var rootContainer: FrameLayout? = null
    private var pageHome: View? = null
    private var pageMusic: View? = null
    private var pageApps: View? = null
    private var pageMap: View? = null
    private var appsGridCard: LinearLayout? = null
    private var lastPinnedSignature: String = "__INIT__"

    private var offscreenBmp: Bitmap? = null
    private var offscreenCanvas: Canvas? = null

    @Volatile var currentPage: Int = PAGE_HOME
        private set

    @Volatile private var started = false
    @Volatile private var dirtyFlag = true
    @Volatile private var layoutDirty = true

    // P1/P2 左侧实时巡航地图控件 + 独立全屏地图页控件 (锁屏全天候无缝可用)
    private var liveCruiseCanvas: DarkRoadMapBackdrop? = null
    private var fullMapCanvas: DarkRoadMapBackdrop? = null
    private var ivLiveMap: ImageView? = null
    private var tvSpeedVal: TextView? = null
    private var tvCruiseRoad: TextView? = null
    private var tvCruiseDetail: TextView? = null
    private var tvMapHintPill: TextView? = null
    private var tvFullMapSpeed: TextView? = null
    private var tvFullMapRoad: TextView? = null
    private var tvFullMapDetail: TextView? = null
    private var tvFullMapBadge: TextView? = null
    private var lastLiveMapRef: Bitmap? = null

    // 实时 GPS 巡航与城市状态 (锁屏时持续工作)
    @Volatile private var gpsSpeedKmh: Int = 0
    @Volatile private var gpsBearing: Float = 0f
    @Volatile private var gpsRoadName: String = ""
    @Volatile private var gpsDistrictName: String = ""
    @Volatile private var gpsLat: Double = Double.NaN
    @Volatile private var gpsLon: Double = Double.NaN
    private var lastGpsLoc: Location? = null
    private var lastGeocodeMs: Long = 0L
    private var lastWeatherFetchMs: Long = 0L
    @Volatile private var weatherFetching: Boolean = false
    private var gpsProviderBound = false
    private var netProviderBound = false
    private var locationReceiverRegistered = false
    private var lastCurrentLocReqMs: Long = 0L

    private val locationStateReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (!started) return
            mainHandler.post {
                ensureLocationProvidersBound(triggerFreshLookup = true)
                refreshWeatherCardInternal()
                refreshCruiseUiInternal()
                notifyDirty()
            }
        }
    }

    // 实时天气状态 (右上天气卡)
    @Volatile private var weatherTempC: Int? = null
    @Volatile private var weatherCode: Int = -1
    @Volatile private var weatherHighC: Int? = null
    @Volatile private var weatherLowC: Int? = null
    @Volatile private var weatherWindKmh: Int? = null

    // P1 右上实时天气卡控件
    private var tvWeatherTemp: TextView? = null
    private var tvWeatherCond: TextView? = null
    private var tvWeatherLoc: TextView? = null
    private var tvWeatherDetail: TextView? = null
    private var weatherIconView: WeatherIconView? = null

    // P1/P2 右下音乐卡
    private var ivCardCover: ImageView? = null
    private var tvCardSong: TextView? = null
    private var tvCardArtist: TextView? = null
    private var tvCardLyric: TextView? = null
    private var pbCardMusic: ProgressBar? = null
    private var btnCardPlay: ImageView? = null

    // 全屏音乐页控件
    private var ivBigCover: ImageView? = null
    private var tvBigTitle: TextView? = null
    private var tvBigArtist: TextView? = null
    private var tvBigTimeL: TextView? = null
    private var tvBigTimeR: TextView? = null
    private var pbBigMusic: ProgressBar? = null
    private var btnBigPlay: ImageView? = null

    // 封面与播放态缓存 (按曲目+尺寸签名去重，根除 Android 13 Binder 每秒新建 Bitmap 引发的 GC 与全屏重绘!)
    private var lastArtKey: String = "__INIT__"
    private var lastScaledCover: Bitmap? = null
    private var lastPlayState: Boolean? = null

    private val gpsListener = object : LocationListener {
        override fun onLocationChanged(loc: Location) {
            lastGpsLoc = loc
            gpsLat = loc.latitude
            gpsLon = loc.longitude
            if (loc.hasSpeed()) {
                gpsSpeedKmh = (loc.speed * 3.6f).toInt().coerceIn(0, 299)
            }
            if (loc.hasBearing() && loc.speed > 0.8f) {
                gpsBearing = loc.bearing
            }
            liveCruiseCanvas?.updateLocation(loc.latitude, loc.longitude, gpsBearing, gpsSpeedKmh)
            fullMapCanvas?.updateLocation(loc.latitude, loc.longitude, gpsBearing, gpsSpeedKmh)
            val now = SystemClock.elapsedRealtime()
            if (now - lastGeocodeMs > 15000L) {
                lastGeocodeMs = now
                val lat = loc.latitude
                val lon = loc.longitude
                thread(name = "zcar-geocode") {
                    try {
                        val gc = Geocoder(outerContext, Locale.CHINA)
                        @Suppress("DEPRECATION")
                        val list = gc.getFromLocation(lat, lon, 1)
                        val addr = list?.firstOrNull()
                        val street = addr?.thoroughfare?.takeIf { it.isNotBlank() }
                            ?: addr?.subLocality?.takeIf { it.isNotBlank() }
                            ?: addr?.locality.orEmpty()
                        val district = addr?.subLocality?.takeIf { it.isNotBlank() }
                            ?: addr?.locality?.takeIf { it.isNotBlank() }
                            ?: street
                        if (street.isNotBlank()) gpsRoadName = street
                        if (district.isNotBlank()) gpsDistrictName = district
                        refreshCruiseUi()
                    } catch (_: Throwable) {}
                }
            }
            if (now - lastWeatherFetchMs > 15 * 60 * 1000L || weatherTempC == null) {
                fetchLiveWeatherAsync(loc.latitude, loc.longitude, force = false)
            }
            refreshCruiseUi()
        }
        @Deprecated("Deprecated in Java")
        override fun onStatusChanged(provider: String?, status: Int, extras: Bundle?) {}
        override fun onProviderEnabled(provider: String) {
            ensureLocationProvidersBound(triggerFreshLookup = true)
            refreshWeatherCardInternal()
            refreshCruiseUiInternal()
            notifyDirty()
        }
        override fun onProviderDisabled(provider: String) {
            if (provider == LocationManager.GPS_PROVIDER) gpsProviderBound = false
            if (provider == LocationManager.NETWORK_PROVIDER) netProviderBound = false
            refreshWeatherCardInternal()
            refreshCruiseUiInternal()
            notifyDirty()
        }
    }

    private val uiTicker = object : Runnable {
        override fun run() {
            if (!started) return
            var changed = false
            // 动态检测手机位置服务是否刚开启：即使连上后才打开定位，1秒内立即绑定定位并拉取地图与天气!
            if (!gpsProviderBound || !netProviderBound || gpsLat.isNaN()) {
                ensureLocationProvidersBound(triggerFreshLookup = gpsLat.isNaN())
            }
            if (refreshWeatherCardInternal()) changed = true
            if (refreshCruiseUiInternal()) changed = true
            if (refreshMediaUiInternal()) changed = true
            val spd = if (AmapAutoBridge.snapshot.active && AmapAutoBridge.snapshot.speedKmh > 0) {
                AmapAutoBridge.snapshot.speedKmh
            } else gpsSpeedKmh
            if (liveCruiseCanvas?.updateMotion(gpsBearing, spd) == true) changed = true
            if (fullMapCanvas?.updateMotion(gpsBearing, spd) == true) changed = true
            if (changed) notifyDirty()
            mainHandler.postDelayed(this, 1000L)
        }
    }

    fun start() {
        mainHandler.post {
            if (started) return@post
            started = true
            val container = FrameLayout(context).apply {
                setBackgroundColor(Color.parseColor("#04070D"))
            }
            val home = buildP1SplitHomePage()
            val music = buildFullMusicPage().apply { visibility = View.GONE }
            val apps = buildP3AppsGridPage().apply { visibility = View.GONE }
            val fullMap = buildFullScreenMapPage().apply { visibility = View.GONE }
            pageHome = home
            pageMusic = music
            pageApps = apps
            pageMap = fullMap

            container.addView(home, FrameLayout.LayoutParams(widthPx, heightPx))
            container.addView(music, FrameLayout.LayoutParams(widthPx, heightPx))
            container.addView(apps, FrameLayout.LayoutParams(widthPx, heightPx))
            container.addView(fullMap, FrameLayout.LayoutParams(widthPx, heightPx))
            rootContainer = container

            layoutRootNow(container)
            startGpsCruise()
            refreshWeatherCardInternal()
            refreshCruiseUiInternal()
            refreshMediaUiInternal()
            notifyDirty()
            mainHandler.postDelayed(uiTicker, 1000L)
        }
    }

    fun stop() {
        started = false
        mainHandler.removeCallbacksAndMessages(null)
        mainHandler.post {
            stopGpsCruise()
            liveCruiseCanvas?.release()
            fullMapCanvas?.release()
            rootContainer = null
            try { offscreenBmp?.recycle() } catch (_: Throwable) {}
            offscreenBmp = null
            offscreenCanvas = null
        }
    }

    private fun layoutRootNow(root: View) {
        val wSpec = View.MeasureSpec.makeMeasureSpec(widthPx, View.MeasureSpec.EXACTLY)
        val hSpec = View.MeasureSpec.makeMeasureSpec(heightPx, View.MeasureSpec.EXACTLY)
        root.measure(wSpec, hSpec)
        root.layout(0, 0, widthPx, heightPx)
        layoutDirty = false
    }

    fun markDirty() {
        notifyDirty()
    }

    /** 响应手机内存紧张 (如打开高像素相机) 主动释放瓦片缓存，显著降低被系统 LMKD 挤掉的风险 */
    fun trimMemory() {
        try { SharedMapTilePool.tileCache.evictAll() } catch (_: Throwable) {}
    }

    private fun notifyDirty() {
        dirtyFlag = true
        onFrameDirty()
    }

    /** 零拷贝原生 RGB_565 离屏渲染 (跳过 ARGB8888->RGB565 35万像素循环，耗时 < 1ms!) */
    fun renderToRgb565(outRgb565: ShortArray, force: Boolean = false): Boolean {
        if (!started || outRgb565.size < widthPx * heightPx) return false
        if (!force && !dirtyFlag) return false

        val latch = CountDownLatch(1)
        var rendered = false
        mainHandler.post {
            try {
                val root = rootContainer
                if (root != null && started) {
                    if (offscreenBmp == null || offscreenBmp?.isRecycled == true) {
                        offscreenBmp = Bitmap.createBitmap(widthPx, heightPx, Bitmap.Config.RGB_565)
                        offscreenCanvas = Canvas(offscreenBmp!!)
                        layoutDirty = true
                    }
                    if (layoutDirty || root.isLayoutRequested) {
                        layoutRootNow(root)
                    }
                    val canvas = offscreenCanvas!!
                    val bmp = offscreenBmp!!
                    canvas.drawColor(Color.parseColor("#04070D"))
                    root.draw(canvas)
                    bmp.copyPixelsToBuffer(ShortBuffer.wrap(outRgb565, 0, widthPx * heightPx))
                    dirtyFlag = false
                    rendered = true
                }
            } catch (_: Throwable) {
            } finally {
                latch.countDown()
            }
        }
        try {
            latch.await(150L, TimeUnit.MILLISECONDS)
        } catch (_: InterruptedException) {
        }
        return rendered
    }

    private fun isLocationServiceEnabled(): Boolean {
        return try {
            val lm = outerContext.getSystemService(Context.LOCATION_SERVICE) as LocationManager
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                lm.isLocationEnabled
            } else {
                lm.isProviderEnabled(LocationManager.GPS_PROVIDER) ||
                    lm.isProviderEnabled(LocationManager.NETWORK_PROVIDER)
            }
        } catch (_: Throwable) {
            false
        }
    }

    private fun startGpsCruise() {
        if (!locationReceiverRegistered) {
            try {
                val f = IntentFilter().apply {
                    addAction(LocationManager.PROVIDERS_CHANGED_ACTION)
                    addAction(LocationManager.MODE_CHANGED_ACTION)
                }
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    outerContext.registerReceiver(locationStateReceiver, f, Context.RECEIVER_EXPORTED)
                } else {
                    outerContext.registerReceiver(locationStateReceiver, f)
                }
                locationReceiverRegistered = true
            } catch (_: Throwable) {}
        }
        ensureLocationProvidersBound(triggerFreshLookup = true)
    }

    /** 实时绑定可用定位源：支持连接后再打开手机位置服务，立即激活 GPS/网络定位并触发首帧地图与天气刷新 */
    @SuppressLint("MissingPermission")
    private fun ensureLocationProvidersBound(triggerFreshLookup: Boolean) {
        try {
            val hasFine = outerContext.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED
            val hasCoarse = outerContext.checkSelfPermission(Manifest.permission.ACCESS_COARSE_LOCATION) == PackageManager.PERMISSION_GRANTED
            if (!hasFine && !hasCoarse) return
            val lm = outerContext.getSystemService(Context.LOCATION_SERVICE) as LocationManager
            val gpsOn = hasFine && try { lm.isProviderEnabled(LocationManager.GPS_PROVIDER) } catch (_: Throwable) { false }
            val netOn = try { lm.isProviderEnabled(LocationManager.NETWORK_PROVIDER) } catch (_: Throwable) { false }

            var newlyBound = false
            if (gpsOn && !gpsProviderBound) {
                try {
                    lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1000L, 1f, gpsListener, Looper.getMainLooper())
                    gpsProviderBound = true
                    newlyBound = true
                } catch (_: Throwable) {}
            } else if (!gpsOn) {
                gpsProviderBound = false
            }

            if (netOn && !netProviderBound) {
                try {
                    lm.requestLocationUpdates(LocationManager.NETWORK_PROVIDER, 3000L, 5f, gpsListener, Looper.getMainLooper())
                    netProviderBound = true
                    newlyBound = true
                } catch (_: Throwable) {}
            } else if (!netOn) {
                netProviderBound = false
            }

            if (newlyBound || triggerFreshLookup) {
                val last = (if (gpsOn) try { lm.getLastKnownLocation(LocationManager.GPS_PROVIDER) } catch (_: Throwable) { null } else null)
                    ?: (if (netOn) try { lm.getLastKnownLocation(LocationManager.NETWORK_PROVIDER) } catch (_: Throwable) { null } else null)
                    ?: try { lm.getLastKnownLocation(LocationManager.PASSIVE_PROVIDER) } catch (_: Throwable) { null }
                if (last != null) {
                    gpsListener.onLocationChanged(last)
                }
                // Android 11+ 刚打开位置服务时主动发起一次 getCurrentLocation 加速首定位 (8 秒节流)
                val now = SystemClock.elapsedRealtime()
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && (gpsOn || netOn) &&
                    (newlyBound || (gpsLat.isNaN() && now - lastCurrentLocReqMs >= 8000L))
                ) {
                    lastCurrentLocReqMs = now
                    val activeProvider = if (netOn) LocationManager.NETWORK_PROVIDER else LocationManager.GPS_PROVIDER
                    try {
                        lm.getCurrentLocation(activeProvider, null, outerContext.mainExecutor) { loc ->
                            if (loc != null && started) {
                                mainHandler.post { gpsListener.onLocationChanged(loc) }
                            }
                        }
                    } catch (_: Throwable) {}
                    if (gpsOn && activeProvider != LocationManager.GPS_PROVIDER) {
                        try {
                            lm.getCurrentLocation(LocationManager.GPS_PROVIDER, null, outerContext.mainExecutor) { loc ->
                                if (loc != null && started) {
                                    mainHandler.post { gpsListener.onLocationChanged(loc) }
                                }
                            }
                        } catch (_: Throwable) {}
                    }
                }
            }
        } catch (_: Throwable) {}
    }

    private fun stopGpsCruise() {
        if (locationReceiverRegistered) {
            try { outerContext.unregisterReceiver(locationStateReceiver) } catch (_: Throwable) {}
            locationReceiverRegistered = false
        }
        if (gpsProviderBound || netProviderBound) {
            try {
                val lm = outerContext.getSystemService(Context.LOCATION_SERVICE) as LocationManager
                lm.removeUpdates(gpsListener)
            } catch (_: Throwable) {}
        }
        gpsProviderBound = false
        netProviderBound = false
    }

    private inline fun runOnMain(crossinline block: () -> Unit) {
        if (Looper.myLooper() == Looper.getMainLooper()) block() else mainHandler.post { block() }
    }

    fun showHomePage() {
        runOnMain {
            currentPage = PAGE_HOME
            pageHome?.visibility = View.VISIBLE
            pageMusic?.visibility = View.GONE
            pageApps?.visibility = View.GONE
            pageMap?.visibility = View.GONE
            layoutDirty = true
            refreshCruiseUiInternal()
            refreshMediaUiInternal()
            notifyDirty()
        }
    }

    fun showMusicPage() {
        runOnMain {
            currentPage = PAGE_MUSIC
            pageHome?.visibility = View.GONE
            pageMusic?.visibility = View.VISIBLE
            pageApps?.visibility = View.GONE
            pageMap?.visibility = View.GONE
            layoutDirty = true
            refreshMediaUiInternal()
            notifyDirty()
        }
    }

    fun showAppsPage() {
        runOnMain {
            currentPage = PAGE_APPS
            pageHome?.visibility = View.GONE
            pageMusic?.visibility = View.GONE
            pageApps?.visibility = View.VISIBLE
            pageMap?.visibility = View.GONE
            populateAppsGridCard(force = false)
            layoutDirty = true
            notifyDirty()
        }
    }

    /** 独立全屏实时地图页 (手机锁屏时无缝承接高德车机导航/巡航，永不退出也永不出现锁屏灰屏) */
    fun showMapPage() {
        runOnMain {
            currentPage = PAGE_MAP
            pageHome?.visibility = View.GONE
            pageMusic?.visibility = View.GONE
            pageApps?.visibility = View.GONE
            pageMap?.visibility = View.VISIBLE
            if (!gpsLat.isNaN() && !gpsLon.isNaN()) {
                fullMapCanvas?.updateLocation(gpsLat, gpsLon, gpsBearing, gpsSpeedKmh)
            }
            layoutDirty = true
            refreshCruiseUiInternal()
            notifyDirty()
        }
    }

    /** 仅上报到状态栏日志，绝不覆盖音乐卡片的歌词/专辑文案 */
    fun updateTip(msg: String) {
        onStatusBanner(msg)
    }

    /**
     * 离屏 View 树精准递归命中测试:
     *   彻底绕过 Android 7~17 未挂载 Window 的 View.post(PerformClick) 静默吞点击的框架缺陷!
     *   无论手机亮屏/锁屏，地图卡、音乐卡、天气卡、‹ 主页、播放/音量与应用图标全部 1ms 同步触发 performClick()!
     */
    private fun findClickableViewAt(v: View, localX: Float, localY: Float): View? {
        if (v.visibility != View.VISIBLE || !v.isEnabled) return null
        if (localX < 0f || localY < 0f || localX >= v.width || localY >= v.height) return null
        if (v is ViewGroup) {
            for (i in v.childCount - 1 downTo 0) {
                val child = v.getChildAt(i)
                val cx = localX - child.left + v.scrollX
                val cy = localY - child.top + v.scrollY
                val hit = findClickableViewAt(child, cx, cy)
                if (hit != null) return hit
            }
        }
        return if (v.isClickable) v else null
    }

    /** 将车机触控坐标精准直达离屏 View 树点击回调 (锁屏也 100% 即时响应!) */
    fun dispatchCarTouch(action: Int, x: Float, y: Float) {
        mainHandler.post {
            val root = rootContainer ?: return@post
            if (layoutDirty || root.width != widthPx || root.height != heightPx) {
                layoutRootNow(root)
            }
            when (action) {
                0 -> {
                    touchDownX = x
                    touchDownY = y
                }
                2 -> {
                    val dx = x - touchDownX
                    val dy = y - touchDownY
                    if (dx * dx + dy * dy <= 56f * 56f) {
                        val hit = findClickableViewAt(root, x, y)
                            ?: findClickableViewAt(root, touchDownX, touchDownY)
                        if (hit != null) {
                            try {
                                hit.performClick()
                            } catch (_: Throwable) {}
                            notifyDirty()
                            mainHandler.postDelayed({
                                if (refreshMediaUiInternal()) notifyDirty()
                            }, 160L)
                        }
                    }
                }
            }
        }
    }

    // ==================== P1/P2 分屏主页 (对标 P1 高对比曜石黑 + 纯矢量) ====================
    private fun buildP1SplitHomePage(): View {
        val root = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(12, 12, 12, 12)
        }

        root.addView(buildP1MapCard(), LinearLayout.LayoutParams(
            0, ViewGroup.LayoutParams.MATCH_PARENT, 0.55f
        ).apply { marginEnd = 10 })

        val rightCol = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
        }
        rightCol.addView(buildP1WeatherCard(), LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 0.34f
        ).apply { bottomMargin = 10 })
        rightCol.addView(buildP1MusicCard(), LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 0.66f
        ))
        root.addView(rightCol, LinearLayout.LayoutParams(
            0, ViewGroup.LayoutParams.MATCH_PARENT, 0.45f
        ))

        return root
    }

    /** P1/P2 左侧深黑高对比 3D 实时巡航地图卡 */
    private fun buildP1MapCard(): View {
        val navPkg = findFirstInstalled(
            listOf(
                AppSettings(outerContext).preferredNaviPackage,
                "com.autonavi.amapauto",
                "com.autonavi.minimap",
                "com.baidu.BaiduMap",
                "com.tencent.map"
            )
        )
        val navName = when (navPkg) {
            "com.autonavi.amapauto" -> "高德车机"
            "com.autonavi.minimap" -> "高德地图"
            "com.baidu.BaiduMap" -> "百度地图"
            "com.tencent.map" -> "腾讯地图"
            else -> "地图导航"
        }

        val frame = FrameLayout(context).apply {
            background = solidCard("#081120", "#475569", 20, 2)
            clipToOutline = true
            isClickable = true
            setOnClickListener {
                if (navPkg != null) onLaunchAppOnCarDisplay(navPkg, navName)
            }
        }

        val mapCanvas = DarkRoadMapBackdrop(context) {
            mainHandler.post { notifyDirty() }
        }
        liveCruiseCanvas = mapCanvas
        frame.addView(mapCanvas, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
        ))

        ivLiveMap = ImageView(context).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            visibility = View.GONE
        }
        frame.addView(ivLiveMap, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
        ))

        // 左上纯黑高对比圆形车速表
        val speedCircle = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Color.parseColor("#04070D"))
                setStroke(2, Color.parseColor("#60A5FA"))
            }
        }
        tvSpeedVal = TextView(context).apply {
            text = "0"
            pxSize(26f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            gravity = Gravity.CENTER
        }
        speedCircle.addView(tvSpeedVal)
        speedCircle.addView(TextView(context).apply {
            text = "km/h"
            pxSize(10f)
            setTextColor(Color.parseColor("#CBD5E1"))
            gravity = Gravity.CENTER
        })
        frame.addView(speedCircle, FrameLayout.LayoutParams(sc(74), sc(74)).apply {
            gravity = Gravity.TOP or Gravity.START
            leftMargin = sc(14)
            topMargin = sc(14)
        })

        // 右上高对比实时路名与巡航胶囊
        val cruiseBox = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            background = solidCard("#04070D", "#475569", 14, 2)
            setPadding(12, 8, 12, 8)
        }
        tvCruiseRoad = TextView(context).apply {
            text = "实时巡航"
            pxSize(14f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        tvCruiseDetail = TextView(context).apply {
            text = "GPS 定位中"
            pxSize(11f)
            setTextColor(Color.parseColor("#93C5FD"))
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, 3, 0, 0)
        }
        cruiseBox.addView(tvCruiseRoad)
        cruiseBox.addView(tvCruiseDetail)
        frame.addView(cruiseBox, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            gravity = Gravity.TOP or Gravity.END
            leftMargin = sc(98)
            rightMargin = sc(14)
            topMargin = sc(16)
        })

        // 居中白色俯视矢量车标
        val carIcon = ImageView(context).apply {
            setImageResource(R.drawable.ic_car_top_white)
            scaleType = ImageView.ScaleType.FIT_CENTER
        }
        frame.addView(carIcon, FrameLayout.LayoutParams(sc(36), sc(54)).apply {
            gravity = Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
            bottomMargin = sc(62)
        })

        // 底部左侧当前道路 + 右下高德矢量角标
        tvMapHintPill = TextView(context).apply {
            text = "实时巡航"
            pxSize(11.5f)
            setTextColor(Color.WHITE)
            background = solidCard("#04070D", "#475569", 14, 1)
            setPadding(12, 5, 12, 5)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        frame.addView(tvMapHintPill, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            gravity = Gravity.BOTTOM or Gravity.START
            leftMargin = 14
            bottomMargin = 14
        })

        val brandRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = roundBg("#2563EB", 14)
            setPadding(10, 5, 12, 5)
        }
        brandRow.addView(ImageView(context).apply {
            setImageResource(R.drawable.ic_amap_nav_vec)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(15, 15).apply { marginEnd = 5 }
        })
        brandRow.addView(TextView(context).apply {
            text = navName
            pxSize(12f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
        })
        frame.addView(brandRow, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            gravity = Gravity.BOTTOM or Gravity.END
            rightMargin = 14
            bottomMargin = 14
        })

        return frame
    }

    /** P1 右上「实时天气」高对比卡片 (矢量天气图标 + 温度/区间/风速 + 点击即刷) */
    private fun buildP1WeatherCard(): View {
        val card = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = solidCard("#0D1422", "#475569", 20, 2)
            setPadding(16, 10, 14, 10)
            isClickable = true
            setOnClickListener {
                if (!gpsLat.isNaN() && !gpsLon.isNaN()) {
                    fetchLiveWeatherAsync(gpsLat, gpsLon, force = true)
                }
            }
        }

        val left = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }

        val tempRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.BOTTOM
        }
        tvWeatherTemp = TextView(context).apply {
            text = "--°"
            pxSize(27f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
        }
        tvWeatherCond = TextView(context).apply {
            text = "定位获取中"
            pxSize(14f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.parseColor("#38BDF8"))
            setPadding(8, 0, 0, 3)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        tempRow.addView(tvWeatherTemp)
        tempRow.addView(tvWeatherCond)
        left.addView(tempRow)

        tvWeatherLoc = TextView(context).apply {
            text = "实时天气"
            pxSize(13f)
            setTextColor(Color.parseColor("#E2E8F0"))
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, 2, 0, 2)
        }
        left.addView(tvWeatherLoc)

        tvWeatherDetail = TextView(context).apply {
            text = "点击刷新当前天气"
            pxSize(11.5f)
            setTextColor(Color.parseColor("#94A3B8"))
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        left.addView(tvWeatherDetail)
        card.addView(left)

        val iconView = WeatherIconView(context)
        weatherIconView = iconView
        card.addView(iconView, LinearLayout.LayoutParams(sc(72), sc(72)))
        return card
    }

    /** P1/P2 右下音乐卡片 (整卡任意空白/封面/歌名/歌词区点击直达全屏音乐，三个播放键独立直达控制) */
    private fun buildP1MusicCard(): View {
        val card = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            background = solidCard("#0D1422", "#475569", 20, 2)
            setPadding(16, 14, 16, 12)
            isClickable = true
            setOnClickListener { showMusicPage() }
        }

        val topRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            isClickable = true
            setOnClickListener { showMusicPage() }
        }
        val titleCol = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = 10
            }
        }
        tvCardSong = TextView(context).apply {
            text = "等待播放音乐"
            pxSize(17.5f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        tvCardArtist = TextView(context).apply {
            text = "点击展开全屏音乐"
            pxSize(13f)
            setTextColor(Color.parseColor("#93C5FD"))
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, 4, 0, 0)
        }
        titleCol.addView(tvCardSong)
        titleCol.addView(tvCardArtist)
        topRow.addView(titleCol)

        ivCardCover = ImageView(context).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            background = roundBg("#1E293B", sc(14))
            clipToOutline = true
            setImageResource(R.drawable.ic_music_cover_vec)
            layoutParams = LinearLayout.LayoutParams(sc(78), sc(78))
        }
        topRow.addView(ivCardCover)
        card.addView(topRow)

        tvCardLyric = TextView(context).apply {
            text = "打开音乐播放即可同步显示"
            pxSize(13.5f)
            setTextColor(Color.parseColor("#E2E8F0"))
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, 12, 0, 8)
            isClickable = true
            setOnClickListener { showMusicPage() }
        }
        card.addView(tvCardLyric)

        pbCardMusic = ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 1000
            progress = 0
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 6)
        }
        card.addView(pbCardMusic)

        card.addView(View(context).apply { layoutParams = LinearLayout.LayoutParams(1, 0, 1f) })

        val ctrlRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 52)
        }
        ctrlRow.addView(makeCircleIconButton(R.drawable.ic_media_prev_vec, "#1E293B", 10) {
            CarMediaListenerService.skipPrev(outerContext)
            mainHandler.postDelayed({ refreshMediaUiInternal(); notifyDirty() }, 300L)
        }, LinearLayout.LayoutParams(44, 44).apply { marginEnd = 20 })

        btnCardPlay = makeCircleIconButton(R.drawable.ic_media_play_vec, "#FFFFFF", 12) {
            CarMediaListenerService.togglePlayPause(outerContext)
            mainHandler.postDelayed({ refreshMediaUiInternal(); notifyDirty() }, 300L)
        }
        ctrlRow.addView(btnCardPlay, LinearLayout.LayoutParams(52, 52).apply { marginEnd = 20 })

        ctrlRow.addView(makeCircleIconButton(R.drawable.ic_media_next_vec, "#1E293B", 10) {
            CarMediaListenerService.skipNext(outerContext)
            mainHandler.postDelayed({ refreshMediaUiInternal(); notifyDirty() }, 300L)
        }, LinearLayout.LayoutParams(44, 44))

        card.addView(ctrlRow)
        return card
    }

    // ==================== 全屏音乐界面 (高对比纯黑 + 纯圆润矢量键) ====================
    private fun buildFullMusicPage(): View {
        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(16, 14, 16, 14)
        }

        val topBar = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, 12)
        }
        topBar.addView(makePillTextButton("‹ 主页", "#1E293B", Color.WHITE, 13.5f, 38) {
            showHomePage()
        }, LinearLayout.LayoutParams(98, 38).apply { marginEnd = 12 })

        topBar.addView(TextView(context).apply {
            text = "车载音乐"
            pxSize(16f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })

        val musPkg = findFirstInstalled(
            listOf(
                AppSettings(outerContext).preferredMusicPackage,
                "com.tencent.qqmusic",
                "com.netease.cloudmusic",
                "com.luna.music",
                "com.kugou.android",
                "cn.kuwo.player",
                "com.miui.player",
                "com.ximalaya.ting.android"
            )
        )
        topBar.addView(makePillTextButton("打开音乐App", "#2563EB", Color.WHITE, 13f, 38) {
            if (musPkg != null) onLaunchAppOnCarDisplay(musPkg, "音乐")
        }, LinearLayout.LayoutParams(126, 38))
        root.addView(topBar)

        val mainCard = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = solidCard("#0D1422", "#475569", 24, 2)
            setPadding(24, 20, 24, 20)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }

        ivBigCover = ImageView(context).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            background = roundBg("#1E293B", sc(24))
            clipToOutline = true
            setImageResource(R.drawable.ic_music_cover_vec)
            layoutParams = LinearLayout.LayoutParams(sc(220), sc(220)).apply { marginEnd = sc(26) }
        }
        mainCard.addView(ivBigCover)

        val infoCol = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
        }

        tvBigTitle = TextView(context).apply {
            text = "等待音乐播放"
            pxSize(24f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
        }
        infoCol.addView(tvBigTitle)

        tvBigArtist = TextView(context).apply {
            text = "支持 QQ音乐 / 网易云 / 汽水 / 酷狗"
            pxSize(14f)
            setTextColor(Color.parseColor("#93C5FD"))
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, 6, 0, 16)
        }
        infoCol.addView(tvBigArtist)

        pbBigMusic = ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 1000
            progress = 0
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 10)
        }
        infoCol.addView(pbBigMusic)

        val timeRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = 4
                bottomMargin = 16
            }
        }
        tvBigTimeL = TextView(context).apply {
            text = "00:00"
            pxSize(12f)
            setTextColor(Color.parseColor("#CBD5E1"))
        }
        tvBigTimeR = TextView(context).apply {
            text = "00:00"
            pxSize(12f)
            setTextColor(Color.parseColor("#CBD5E1"))
        }
        timeRow.addView(tvBigTimeL)
        timeRow.addView(View(context).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
        timeRow.addView(tvBigTimeR)
        infoCol.addView(timeRow)

        val playRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 80)
        }
        playRow.addView(makeCircleIconButton(R.drawable.ic_media_prev_vec, "#1E293B", 15) {
            CarMediaListenerService.skipPrev(outerContext)
            mainHandler.postDelayed({ refreshMediaUiInternal(); notifyDirty() }, 300L)
        }, LinearLayout.LayoutParams(58, 58).apply { marginEnd = 28 })

        btnBigPlay = makeCircleIconButton(R.drawable.ic_media_play_vec, "#FFFFFF", 20) {
            CarMediaListenerService.togglePlayPause(outerContext)
            mainHandler.postDelayed({ refreshMediaUiInternal(); notifyDirty() }, 300L)
        }
        playRow.addView(btnBigPlay, LinearLayout.LayoutParams(76, 76).apply { marginEnd = 28 })

        playRow.addView(makeCircleIconButton(R.drawable.ic_media_next_vec, "#1E293B", 15) {
            CarMediaListenerService.skipNext(outerContext)
            mainHandler.postDelayed({ refreshMediaUiInternal(); notifyDirty() }, 300L)
        }, LinearLayout.LayoutParams(58, 58))
        infoCol.addView(playRow)

        infoCol.addView(View(context).apply { layoutParams = LinearLayout.LayoutParams(1, 14) })

        val volRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }
        volRow.addView(makePillTextButton("音量 −", "#1E293B", Color.WHITE, 13.5f, 40) {
            CarMediaListenerService.adjustVolume(outerContext, up = false)
            refreshMediaUiInternal()
            notifyDirty()
        }, LinearLayout.LayoutParams(0, 40, 1f).apply { marginEnd = 12 })
        volRow.addView(makePillTextButton("音量 +", "#1E293B", Color.WHITE, 13.5f, 40) {
            CarMediaListenerService.adjustVolume(outerContext, up = true)
            refreshMediaUiInternal()
            notifyDirty()
        }, LinearLayout.LayoutParams(0, 40, 1f))
        infoCol.addView(volRow)

        mainCard.addView(infoCol)
        root.addView(mainCard)
        return root
    }

    // ==================== P3 风格 2x5 真实图标应用桌面 ====================
    private fun buildP3AppsGridPage(): View {
        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(18, 14, 18, 14)
        }

        val topBar = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, 10)
        }
        topBar.addView(makePillTextButton("‹ 主页", "#1E293B", Color.WHITE, 13.5f, 36) {
            showHomePage()
        }, LinearLayout.LayoutParams(92, 36).apply { marginEnd = 12 })
        topBar.addView(TextView(context).apply {
            text = "车载应用"
            pxSize(16f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
        })
        root.addView(topBar)

        val gridCard = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            background = solidCard("#0D1422", "#475569", 22, 2)
            setPadding(12, 16, 12, 12)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        appsGridCard = gridCard
        populateAppsGridCard(force = true)
        root.addView(gridCard)
        return root
    }

    /** 严格仅展示用户手动添加的车载应用 (手机端增删后无需重连，点应用页即刻同步更新) */
    private fun populateAppsGridCard(force: Boolean) {
        val gridCard = appsGridCard ?: return
        val apps = collectCarApps().take(10)
        val sig = apps.joinToString(",") { it.first }
        if (!force && sig == lastPinnedSignature) return
        lastPinnedSignature = sig
        gridCard.removeAllViews()

        if (apps.isEmpty()) {
            val emptyBox = LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
                )
            }
            emptyBox.addView(TextView(context).apply {
                text = "暂未添加车载应用"
                pxSize(17f)
                typeface = Typeface.DEFAULT_BOLD
                setTextColor(Color.WHITE)
                gravity = Gravity.CENTER
            })
            emptyBox.addView(TextView(context).apply {
                text = "请在手机 ZCarlink+【应用】页点击「+ 添加手机应用」自由勾选"
                pxSize(12.5f)
                setTextColor(Color.parseColor("#94A3B8"))
                gravity = Gravity.CENTER
                setPadding(sc(16), sc(10), sc(16), 0)
            })
            gridCard.addView(emptyBox)
            layoutDirty = true
            return
        }

        val pm = outerContext.packageManager
        for (r in 0 until 2) {
            val row = LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
            }
            for (c in 0 until 5) {
                val item = apps.getOrNull(r * 5 + c)
                val cell = LinearLayout(context).apply {
                    orientation = LinearLayout.VERTICAL
                    gravity = Gravity.CENTER
                    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
                }
                if (item != null) {
                    val (pkg, label) = item
                    val iconView = ImageView(context).apply {
                        scaleType = ImageView.ScaleType.FIT_CENTER
                        background = roundBg("#1E293B", sc(18))
                        clipToOutline = true
                        layoutParams = LinearLayout.LayoutParams(sc(70), sc(70))
                        val dr = try { pm.getApplicationIcon(pkg) } catch (_: Throwable) { null }
                        if (dr != null) setImageDrawable(dr) else setImageResource(R.drawable.ic_launcher_foreground)
                    }
                    val lblView = TextView(context).apply {
                        text = label
                        pxSize(13f)
                        setTextColor(Color.WHITE)
                        gravity = Gravity.CENTER
                        maxLines = 1
                        ellipsize = TextUtils.TruncateAt.END
                        setPadding(4, 8, 4, 0)
                    }
                    cell.isClickable = true
                    cell.setOnClickListener {
                        onLaunchAppOnCarDisplay(pkg, label)
                    }
                    cell.addView(iconView)
                    cell.addView(lblView)
                }
                row.addView(cell)
            }
            gridCard.addView(row)
        }
        layoutDirty = true
    }

    // ==================== 全屏实时暗夜地图页 (手机锁屏全天候可用，带高德 TBT 引导与缩放) ====================
    private fun buildFullScreenMapPage(): View {
        val navPkg = findFirstInstalled(
            listOf(
                AppSettings(outerContext).preferredNaviPackage,
                "com.autonavi.amapauto",
                "com.autonavi.minimap",
                "com.baidu.BaiduMap",
                "com.tencent.map"
            )
        )
        val navName = when (navPkg) {
            "com.autonavi.amapauto" -> "高德车机"
            "com.autonavi.minimap" -> "高德地图"
            "com.baidu.BaiduMap" -> "百度地图"
            "com.tencent.map" -> "腾讯地图"
            else -> "地图导航"
        }

        val root = FrameLayout(context).apply {
            setBackgroundColor(Color.parseColor("#04070D"))
        }

        val mapCanvas = DarkRoadMapBackdrop(context, isFullScreen = true) {
            mainHandler.post { notifyDirty() }
        }
        fullMapCanvas = mapCanvas
        root.addView(mapCanvas, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
        ))

        // 顶部左侧浮动 TBT 导航 / 实时巡航卡片
        val hudCard = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            background = solidCard("#E6060D1A", "#38BDF8", sc(18), 2)
            setPadding(sc(16), sc(10), sc(16), sc(10))
        }
        tvFullMapRoad = TextView(context).apply {
            text = "实时暗夜地图巡航"
            pxSize(17f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        tvFullMapDetail = TextView(context).apply {
            text = "GPS 实时定位中 · 锁屏持续运行"
            pxSize(12.5f)
            setTextColor(Color.parseColor("#93C5FD"))
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, sc(4), 0, 0)
        }
        hudCard.addView(tvFullMapRoad)
        hudCard.addView(tvFullMapDetail)
        root.addView(hudCard, FrameLayout.LayoutParams(
            sc(430), ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            gravity = Gravity.TOP or Gravity.START
            leftMargin = sc(16)
            topMargin = sc(14)
        })

        // 右上返回主页胶囊
        val backHomeBtn = makePillTextButton("‹ 主页", "#CC0B1324", Color.WHITE, 13f, sc(38)) {
            showHomePage()
        }
        root.addView(backHomeBtn, FrameLayout.LayoutParams(sc(86), sc(38)).apply {
            gravity = Gravity.TOP or Gravity.END
            rightMargin = sc(16)
            topMargin = sc(14)
        })

        // 居中白色俯视车标 (对齐 fullMapCanvas 62% 纵向中心点)
        val carIcon = ImageView(context).apply {
            setImageResource(R.drawable.ic_car_top_white)
            scaleType = ImageView.ScaleType.FIT_CENTER
        }
        root.addView(carIcon, FrameLayout.LayoutParams(sc(38), sc(56)).apply {
            gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
            topMargin = (heightPx * 0.62f - sc(28)).roundToInt().coerceAtLeast(sc(80))
        })

        // 左下醒目圆形实时车速表
        val speedCircle = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Color.parseColor("#E604070D"))
                setStroke(2, Color.parseColor("#60A5FA"))
            }
        }
        tvFullMapSpeed = TextView(context).apply {
            text = "0"
            pxSize(27f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            gravity = Gravity.CENTER
        }
        speedCircle.addView(tvFullMapSpeed)
        speedCircle.addView(TextView(context).apply {
            text = "km/h"
            pxSize(10f)
            setTextColor(Color.parseColor("#CBD5E1"))
            gravity = Gravity.CENTER
        })
        root.addView(speedCircle, FrameLayout.LayoutParams(sc(78), sc(78)).apply {
            gravity = Gravity.BOTTOM or Gravity.START
            leftMargin = sc(16)
            bottomMargin = sc(16)
        })

        // 右侧竖向地图缩放与回中控制列 (车载大触控热区)
        val zoomCol = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
        }
        val makeMapCtrl = { label: String, onClick: () -> Unit ->
            TextView(context).apply {
                text = label
                pxSize(18f)
                typeface = Typeface.DEFAULT_BOLD
                setTextColor(Color.WHITE)
                gravity = Gravity.CENTER
                background = solidCard("#E60B1324", "#475569", sc(14), 2)
                isClickable = true
                setOnClickListener {
                    onClick()
                    notifyDirty()
                }
            }
        }
        zoomCol.addView(
            makeMapCtrl("+") { fullMapCanvas?.adjustZoom(+1) },
            LinearLayout.LayoutParams(sc(46), sc(46)).apply { bottomMargin = sc(10) }
        )
        zoomCol.addView(
            makeMapCtrl("−") { fullMapCanvas?.adjustZoom(-1) },
            LinearLayout.LayoutParams(sc(46), sc(46)).apply { bottomMargin = sc(10) }
        )
        zoomCol.addView(
            makeMapCtrl("⌖") { fullMapCanvas?.resetZoom() },
            LinearLayout.LayoutParams(sc(46), sc(46))
        )
        root.addView(zoomCol, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            gravity = Gravity.CENTER_VERTICAL or Gravity.END
            rightMargin = sc(16)
        })

        // 右下状态/切回原厂高德车机按钮
        val switchRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = roundBg("#2563EB", sc(16))
            setPadding(sc(12), sc(7), sc(14), sc(7))
            isClickable = true
            setOnClickListener {
                if (navPkg != null) onLaunchAppOnCarDisplay(navPkg, navName)
            }
        }
        switchRow.addView(ImageView(context).apply {
            setImageResource(R.drawable.ic_amap_nav_vec)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(sc(16), sc(16)).apply { marginEnd = sc(6) }
        })
        tvFullMapBadge = TextView(context).apply {
            text = navName
            pxSize(12.5f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
        }
        switchRow.addView(tvFullMapBadge)
        root.addView(switchRow, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            gravity = Gravity.BOTTOM or Gravity.END
            rightMargin = sc(16)
            bottomMargin = sc(16)
        })

        return root
    }

    /** 跨页面共享的高德暗夜瓦片缓存池 (RGB_565 仅占 ARGB_8888 一半显存，兼顾 0ms 秒切与极低内存抗相机查杀) */
    private object SharedMapTilePool {
        val tileCache = LruCache<String, Bitmap>(32)
        val inFlight = ConcurrentHashMap.newKeySet<String>()
        val failedUntilMs = ConcurrentHashMap<String, Long>()
        val tileExec = Executors.newFixedThreadPool(2)
    }

    /** 真实高德在线暗夜矢量街区巡航地图 + 离线纯矢量兜底 (1:1 像素锐利，锁屏全天候实时更新) */
    private class DarkRoadMapBackdrop(
        ctx: Context,
        private val isFullScreen: Boolean = false,
        private val onTileLoaded: () -> Unit
    ) : View(ctx) {
        private var headingDeg: Float = 0f
        private var dashOffset: Float = 0f
        @Volatile private var curLat: Double = Double.NaN
        @Volatile private var curLon: Double = Double.NaN
        @Volatile private var baseZoom: Int = 16
        @Volatile private var manualZoomOffset: Int = 0
        @Volatile private var released: Boolean = false

        private val curZoom: Int
            get() = (baseZoom + manualZoomOffset).coerceIn(13, 18)

        private val pTile = Paint().apply {
            isFilterBitmap = false
            isDither = false
        }
        private val pRoadMinor = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#1E3A5F")
            strokeWidth = 2.5f
            style = Paint.Style.STROKE
        }
        private val pRoadMain = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#2563EB")
            strokeWidth = 14f
            style = Paint.Style.STROKE
            strokeCap = Paint.Cap.ROUND
        }
        private val pRoadGlow = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#E0F2FE")
            strokeWidth = 3f
            style = Paint.Style.STROKE
            strokeCap = Paint.Cap.ROUND
        }
        private val pCompassRing = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#38BDF8")
            strokeWidth = 2.5f
            style = Paint.Style.STROKE
        }
        private val pCompassFill = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#CC04070D")
            style = Paint.Style.FILL
        }
        private val pDir = Paint(Paint.ANTI_ALIAS_FLAG or Paint.SUBPIXEL_TEXT_FLAG).apply {
            color = Color.WHITE
            textSize = 15f
            textAlign = Paint.Align.CENTER
            typeface = Typeface.DEFAULT_BOLD
        }
        private val pDirHalo = Paint(Paint.ANTI_ALIAS_FLAG or Paint.SUBPIXEL_TEXT_FLAG).apply {
            color = Color.parseColor("#04070D")
            textSize = 15f
            textAlign = Paint.Align.CENTER
            typeface = Typeface.DEFAULT_BOLD
            style = Paint.Style.STROKE
            strokeWidth = 4f
        }
        private val pBlock = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#0F1D33")
            style = Paint.Style.FILL
        }

        fun updateLocation(wgsLat: Double, wgsLon: Double, bearing: Float, speedKmh: Int) {
            val (gLat, gLon) = wgs84ToGcj02(wgsLat, wgsLon)
            curLat = gLat
            curLon = gLon
            headingDeg = bearing
            baseZoom = if (speedKmh >= 75) 15 else 16
        }

        fun adjustZoom(delta: Int) {
            manualZoomOffset = (manualZoomOffset + delta).coerceIn(-3, 2)
        }

        fun resetZoom() {
            manualZoomOffset = 0
        }

        fun updateMotion(bearing: Float, speedKmh: Int): Boolean {
            val changed = (abs(bearing - headingDeg) > 1.5f) || speedKmh > 0
            headingDeg = bearing
            if (speedKmh > 0) {
                dashOffset = (dashOffset + (speedKmh.coerceIn(4, 120) * 0.45f)) % 36f
            }
            return changed
        }

        fun release() {
            released = true
        }

        private fun requestTileAsync(z: Int, tx: Int, ty: Int) {
            if (released) return
            val key = "$z/$tx/$ty"
            if (SharedMapTilePool.tileCache.get(key) != null) return
            val retryAt = SharedMapTilePool.failedUntilMs[key]
            if (retryAt != null && SystemClock.elapsedRealtime() < retryAt) return
            if (!SharedMapTilePool.inFlight.add(key)) return
            try {
                SharedMapTilePool.tileExec.execute {
                    var conn: HttpURLConnection? = null
                    var ok = false
                    try {
                        if (released) return@execute
                        val srv = ((tx + ty) and 3) + 1
                        val url = URL("https://webrd0$srv.is.autonavi.com/appmaptile?lang=zh_cn&size=1&scale=1&style=8&x=$tx&y=$ty&z=$z")
                        conn = (url.openConnection() as HttpURLConnection).apply {
                            connectTimeout = 4500
                            readTimeout = 4500
                            setRequestProperty("User-Agent", "Mozilla/5.0")
                        }
                        if (conn.responseCode == 200) {
                            val raw = conn.inputStream.use { BitmapFactory.decodeStream(it) }
                            if (raw != null) {
                                val nightBmp = transformToNightNavTile(raw)
                                if (nightBmp !== raw) {
                                    try { raw.recycle() } catch (_: Throwable) {}
                                }
                                if (!released) {
                                    SharedMapTilePool.tileCache.put(key, nightBmp)
                                    SharedMapTilePool.failedUntilMs.remove(key)
                                    ok = true
                                    onTileLoaded()
                                }
                            }
                        }
                    } catch (_: Throwable) {
                    } finally {
                        if (!ok && !released) {
                            // 离线/隧道场景 15 秒冷却防频繁重试耗电
                            SharedMapTilePool.failedUntilMs[key] = SystemClock.elapsedRealtime() + 15000L
                        }
                        try { conn?.disconnect() } catch (_: Throwable) {}
                        SharedMapTilePool.inFlight.remove(key)
                    }
                }
            } catch (_: Throwable) {
                SharedMapTilePool.inFlight.remove(key)
            }
        }

        /** 将高德 style=8 白底街区瓦片一次性转为高对比暗夜车载导航配色 (路名白字锐利、路网亮蓝、底色纯黑不刺眼) */
        private fun transformToNightNavTile(src: Bitmap): Bitmap {
            val w = src.width
            val h = src.height
            val px = IntArray(w * h)
            src.getPixels(px, 0, w, 0, 0, w, h)
            for (i in px.indices) {
                val c = px[i]
                val r = (c ushr 16) and 0xFF
                val g = (c ushr 8) and 0xFF
                val b = c and 0xFF
                val luma = (r * 77 + g * 150 + b * 29) ushr 8
                px[i] = when {
                    // 白色普通道路 -> 清晰亮蓝灰路面
                    r >= 249 && g >= 249 && b >= 249 -> 0xFF2B466D.toInt()
                    // 橙黄主干道/快速路/高速 -> 醒目科技蓝主干道
                    r > b + 24 && r > 180 && g > 130 -> 0xFF2563EB.toInt()
                    // 绿地公园 -> 暗夜深翠绿
                    g > r + 10 && g > b + 16 -> 0xFF0C241E.toInt()
                    // 河流湖泊 -> 深夜海蓝
                    b > r + 14 && b > 165 -> 0xFF0A1D3B.toInt()
                    // 深色中文路名与 POI 标注 -> 反相高对比锐利冰白字
                    luma < 158 -> {
                        val v = (((165 - luma) * 255) / 165).coerceIn(145, 255)
                        val vg = (v + 8).coerceAtMost(255)
                        (0xFF shl 24) or (v shl 16) or (vg shl 8) or 255
                    }
                    // 地表底色 -> 曜石黑夜底
                    luma >= 243 -> 0xFF09101C.toInt()
                    // 建筑物轮廓 -> 深蓝灰街区
                    luma >= 215 -> 0xFF142136.toInt()
                    // 道路描边/辅路 -> 清晰路缘线
                    else -> 0xFF1E3656.toInt()
                }
            }
            return Bitmap.createBitmap(px, w, h, Bitmap.Config.RGB_565)
        }

        private fun wgs84ToGcj02(lat: Double, lon: Double): Pair<Double, Double> {
            if (lon < 72.004 || lon > 137.8347 || lat < 0.8293 || lat > 55.8271) return lat to lon
            val a = 6378245.0
            val ee = 0.00669342162296594323
            val x = lon - 105.0
            val y = lat - 35.0
            var dLat = -100.0 + 2.0 * x + 3.0 * y + 0.2 * y * y + 0.1 * x * y + 0.2 * sqrt(abs(x))
            dLat += (20.0 * sin(6.0 * x * PI) + 20.0 * sin(2.0 * x * PI)) * 2.0 / 3.0
            dLat += (20.0 * sin(y * PI) + 40.0 * sin(y / 3.0 * PI)) * 2.0 / 3.0
            dLat += (160.0 * sin(y / 12.0 * PI) + 320.0 * sin(y * PI / 30.0)) * 2.0 / 3.0
            var dLon = 300.0 + x + 2.0 * y + 0.1 * x * x + 0.1 * x * y + 0.1 * sqrt(abs(x))
            dLon += (20.0 * sin(6.0 * x * PI) + 20.0 * sin(2.0 * x * PI)) * 2.0 / 3.0
            dLon += (20.0 * sin(x * PI) + 40.0 * sin(x / 3.0 * PI)) * 2.0 / 3.0
            dLon += (150.0 * sin(x / 12.0 * PI) + 300.0 * sin(x / 30.0 * PI)) * 2.0 / 3.0
            val radLat = lat / 180.0 * PI
            var magic = sin(radLat)
            magic = 1.0 - ee * magic * magic
            val sqrtMagic = sqrt(magic)
            dLat = (dLat * 180.0) / ((a * (1.0 - ee)) / (magic * sqrtMagic) * PI)
            dLon = (dLon * 180.0) / (a / sqrtMagic * cos(radLat) * PI)
            return (lat + dLat) to (lon + dLon)
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val w = width.toFloat()
            val h = height.toFloat()
            if (w <= 0f || h <= 0f) return

            val carCx = w * 0.5f
            val carCy = if (isFullScreen) h * 0.62f else h - 89f
            var drewAnyTile = false

            val lat = curLat
            val lon = curLon
            if (!lat.isNaN() && !lon.isNaN()) {
                val z = curZoom
                val n = (1 shl z).toDouble()
                val worldX = (lon + 180.0) / 360.0 * n * 256.0
                val latRad = Math.toRadians(lat.coerceIn(-85.0, 85.0))
                val worldY = (1.0 - ln(tan(latRad) + 1.0 / cos(latRad)) / PI) / 2.0 * n * 256.0

                val originX = worldX - carCx.toDouble()
                val originY = worldY - carCy.toDouble()
                val minTx = floor(originX / 256.0).toInt()
                val maxTx = floor((originX + w.toDouble()) / 256.0).toInt()
                val minTy = floor(originY / 256.0).toInt()
                val maxTy = floor((originY + h.toDouble()) / 256.0).toInt()
                val maxIdx = (1 shl z) - 1

                for (ty in minTy..maxTy) {
                    if (ty < 0 || ty > maxIdx) continue
                    for (tx in minTx..maxTx) {
                        val wrapTx = ((tx % (maxIdx + 1)) + (maxIdx + 1)) % (maxIdx + 1)
                        val key = "$z/$wrapTx/$ty"
                        val bmp = SharedMapTilePool.tileCache.get(key)
                        if (bmp != null && !bmp.isRecycled) {
                            val drawX = (tx * 256.0 - originX).roundToInt().toFloat()
                            val drawY = (ty * 256.0 - originY).roundToInt().toFloat()
                            canvas.drawBitmap(bmp, drawX, drawY, pTile)
                            drewAnyTile = true
                        } else {
                            requestTileAsync(z, wrapTx, ty)
                        }
                    }
                }
            }

            if (!drewAnyTile) {
                canvas.drawRoundRect(w * 0.08f, h * 0.34f, w * 0.34f, h * 0.54f, 10f, 10f, pBlock)
                canvas.drawRoundRect(w * 0.64f, h * 0.28f, w * 0.90f, h * 0.50f, 10f, 10f, pBlock)
                canvas.drawRoundRect(w * 0.12f, h * 0.62f, w * 0.36f, h * 0.80f, 10f, 10f, pBlock)
                canvas.drawRoundRect(w * 0.66f, h * 0.58f, w * 0.92f, h * 0.78f, 10f, 10f, pBlock)

                val vanishX = w * 0.56f
                val horizonY = h * 0.12f
                for (i in 1..4) {
                    val y = horizonY + (h - horizonY) * (i / 5f)
                    canvas.drawLine(0f, y, w, y + (i - 2) * 14f, pRoadMinor)
                }
                canvas.drawLine(w * 0.15f, h, vanishX - 50f, horizonY, pRoadMinor)
                canvas.drawLine(w * 0.86f, h, vanishX + 60f, horizonY, pRoadMinor)

                val mainPath = Path().apply {
                    moveTo(w * 0.26f, h)
                    lineTo(w * 0.50f, h * 0.64f)
                    lineTo(w * 0.74f, horizonY)
                }
                canvas.drawPath(mainPath, pRoadMain)
                pRoadGlow.pathEffect = DashPathEffect(floatArrayOf(18f, 18f), -dashOffset)
                canvas.drawPath(mainPath, pRoadGlow)
            }

            // 居中高对比车标定位罗盘环 (无论实景瓦片或离线兜底均精确居中于车标)
            val r = 42f
            canvas.drawCircle(carCx, carCy, r, pCompassFill)
            canvas.drawCircle(carCx, carCy, r, pCompassRing)
            val dirs = arrayOf("北" to 0.0, "东" to 90.0, "南" to 180.0, "西" to 270.0)
            for ((lbl, baseDeg) in dirs) {
                val rad = Math.toRadians(baseDeg - headingDeg.toDouble() - 90.0)
                val tx = carCx + ((r + 13f) * cos(rad)).toFloat()
                val ty = carCy + ((r + 13f) * sin(rad)).toFloat() + 5f
                canvas.drawText(lbl, tx, ty, pDirHalo)
                canvas.drawText(lbl, tx, ty, pDir)
            }
        }
    }

    /** 纯矢量抗锯齿实时天气图标 (太阳 / 多云 / 阴 / 雨 / 雷阵雨 / 雪 / 雾) */
    private class WeatherIconView(ctx: Context) : View(ctx) {
        var wmoCode: Int = -1
            set(value) {
                if (field != value) {
                    field = value
                    invalidate()
                }
            }

        private val pSun = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#FBBF24")
            style = Paint.Style.FILL
        }
        private val pRay = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#FCD34D")
            strokeWidth = 3f
            strokeCap = Paint.Cap.ROUND
            style = Paint.Style.STROKE
        }
        private val pCloud = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#E2E8F0")
            style = Paint.Style.FILL
        }
        private val pRain = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#38BDF8")
            strokeWidth = 3.2f
            strokeCap = Paint.Cap.ROUND
            style = Paint.Style.STROKE
        }
        private val pFog = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#94A3B8")
            strokeWidth = 3.5f
            strokeCap = Paint.Cap.ROUND
            style = Paint.Style.STROKE
        }
        private val pSnow = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            style = Paint.Style.FILL
        }

        private fun drawCloud(canvas: Canvas, cx: Float, cy: Float, s: Float) {
            canvas.drawCircle(cx - 12f * s, cy + 2f * s, 11f * s, pCloud)
            canvas.drawCircle(cx + 2f * s, cy - 4f * s, 14f * s, pCloud)
            canvas.drawCircle(cx + 15f * s, cy + 3f * s, 10f * s, pCloud)
            canvas.drawRoundRect(cx - 21f * s, cy + 1f * s, cx + 23f * s, cy + 13f * s, 6f * s, 6f * s, pCloud)
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val cx = width * 0.5f
            val cy = height * 0.5f
            when (wmoCode) {
                0 -> {
                    canvas.drawCircle(cx, cy, 15f, pSun)
                    for (i in 0 until 8) {
                        val a = Math.toRadians(i * 45.0)
                        val c = cos(a).toFloat()
                        val s = sin(a).toFloat()
                        canvas.drawLine(cx + c * 20f, cy + s * 20f, cx + c * 27f, cy + s * 27f, pRay)
                    }
                }
                1, 2, -1 -> {
                    canvas.drawCircle(cx + 10f, cy - 11f, 12f, pSun)
                    drawCloud(canvas, cx - 3f, cy + 6f, 0.92f)
                }
                3 -> {
                    drawCloud(canvas, cx, cy + 2f, 1.05f)
                }
                45, 48 -> {
                    drawCloud(canvas, cx, cy - 6f, 0.88f)
                    canvas.drawLine(cx - 18f, cy + 12f, cx + 18f, cy + 12f, pFog)
                    canvas.drawLine(cx - 14f, cy + 20f, cx + 14f, cy + 20f, pFog)
                }
                in 71..77, 85, 86 -> {
                    drawCloud(canvas, cx, cy - 7f, 0.92f)
                    canvas.drawCircle(cx - 11f, cy + 15f, 3f, pSnow)
                    canvas.drawCircle(cx, cy + 19f, 3f, pSnow)
                    canvas.drawCircle(cx + 11f, cy + 15f, 3f, pSnow)
                }
                else -> {
                    drawCloud(canvas, cx, cy - 8f, 0.92f)
                    canvas.drawLine(cx - 10f, cy + 10f, cx - 14f, cy + 21f, pRain)
                    canvas.drawLine(cx + 1f, cy + 10f, cx - 3f, cy + 21f, pRain)
                    canvas.drawLine(cx + 12f, cy + 10f, cx + 8f, cy + 21f, pRain)
                }
            }
        }
    }

    private fun fetchLiveWeatherAsync(lat: Double, lon: Double, force: Boolean) {
        if (weatherFetching) return
        val now = SystemClock.elapsedRealtime()
        val cooldown = if (weatherTempC != null) 10 * 60 * 1000L else 30 * 1000L
        if (!force && lastWeatherFetchMs > 0L && now - lastWeatherFetchMs < cooldown) return
        weatherFetching = true
        lastWeatherFetchMs = now
        thread(name = "zcar-weather") {
            var conn: HttpURLConnection? = null
            try {
                val urlStr = String.format(
                    Locale.US,
                    "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,weather_code,wind_speed_10m&daily=temperature_2m_max,temperature_2m_min&timezone=auto",
                    lat, lon
                )
                conn = (URL(urlStr).openConnection() as HttpURLConnection).apply {
                    connectTimeout = 5000
                    readTimeout = 5000
                    setRequestProperty("User-Agent", "ZCarlink/2.8")
                }
                if (conn.responseCode == 200) {
                    val body = conn.inputStream.bufferedReader().use { it.readText() }
                    val json = JSONObject(body)
                    val cur = json.optJSONObject("current")
                    if (cur != null) {
                        if (cur.has("temperature_2m")) weatherTempC = cur.optDouble("temperature_2m").roundToInt()
                        if (cur.has("weather_code")) weatherCode = cur.optInt("weather_code", -1)
                        if (cur.has("wind_speed_10m")) weatherWindKmh = cur.optDouble("wind_speed_10m").roundToInt()
                    }
                    val daily = json.optJSONObject("daily")
                    if (daily != null) {
                        val maxArr = daily.optJSONArray("temperature_2m_max")
                        val minArr = daily.optJSONArray("temperature_2m_min")
                        if (maxArr != null && maxArr.length() > 0) weatherHighC = maxArr.optDouble(0).roundToInt()
                        if (minArr != null && minArr.length() > 0) weatherLowC = minArr.optDouble(0).roundToInt()
                    }
                    mainHandler.post {
                        if (refreshWeatherCardInternal()) notifyDirty()
                    }
                }
            } catch (_: Throwable) {
            } finally {
                try { conn?.disconnect() } catch (_: Throwable) {}
                weatherFetching = false
            }
        }
    }

    private fun wmoCodeLabel(code: Int): String = when (code) {
        0 -> "晴"
        1 -> "大部晴朗"
        2 -> "多云"
        3 -> "阴"
        45, 48 -> "雾"
        51, 53, 55, 56, 57 -> "毛毛雨"
        61 -> "小雨"
        63 -> "中雨"
        65 -> "大雨"
        66, 67 -> "冻雨"
        71 -> "小雪"
        73 -> "中雪"
        75, 77 -> "大雪"
        80, 81, 82 -> "阵雨"
        85, 86 -> "阵雪"
        95, 96, 99 -> "雷阵雨"
        else -> "多云"
    }

    private fun refreshWeatherCardInternal(): Boolean {
        var changed = false
        val t = weatherTempC
        val tempStr = if (t != null) "${t}°" else "--°"
        val locEnabled = isLocationServiceEnabled()
        val condStr = when {
            t != null -> wmoCodeLabel(weatherCode)
            !gpsLat.isNaN() -> "获取天气中"
            !locEnabled -> "位置未开启"
            else -> "定位中"
        }
        val locStr = when {
            gpsDistrictName.isNotEmpty() -> "$gpsDistrictName · 实时天气"
            gpsRoadName.isNotEmpty() -> "$gpsRoadName · 实时天气"
            !locEnabled -> "请开启手机位置服务"
            else -> "实时天气"
        }
        val detailStr = if (weatherHighC != null && weatherLowC != null) {
            val wind = weatherWindKmh?.let { " · 风速 ${it}km/h" } ?: ""
            "今日 ${weatherHighC}° / ${weatherLowC}°$wind"
        } else if (t != null) {
            "点击刷新最新天气"
        } else if (!locEnabled) {
            "打开手机定位后自动刷新地图与天气"
        } else {
            "定位成功后自动更新天气"
        }
        if (setTextIfChanged(tvWeatherTemp, tempStr)) changed = true
        if (setTextIfChanged(tvWeatherCond, condStr)) changed = true
        if (setTextIfChanged(tvWeatherLoc, locStr)) changed = true
        if (setTextIfChanged(tvWeatherDetail, detailStr)) changed = true
        if (weatherIconView != null && weatherIconView?.wmoCode != weatherCode) {
            weatherIconView?.wmoCode = weatherCode
            changed = true
        }
        return changed
    }

    private fun setTextIfChanged(tv: TextView?, value: String): Boolean {
        if (tv != null && tv.text?.toString() != value) {
            tv.text = value
            layoutDirty = true
            return true
        }
        return false
    }

    fun refreshCruiseUi() {
        mainHandler.post {
            if (refreshCruiseUiInternal()) notifyDirty()
        }
    }

    private fun refreshCruiseUiInternal(): Boolean {
        var changed = false
        val s = AmapAutoBridge.snapshot
        val showSpeed = if (s.active && s.speedKmh > 0) s.speedKmh else gpsSpeedKmh
        if (setTextIfChanged(tvSpeedVal, showSpeed.toString())) changed = true

        val activeRoad = s.currentRoad.ifBlank { gpsRoadName }
        val roadLine = when {
            s.isNavigating && s.nextRoad.isNotEmpty() -> {
                val seg = AmapAutoBridge.formatDistance(s.segRemainMeters)
                "${AmapAutoBridge.formatTurnLabel(s.turnIcon)} $seg · ${s.nextRoad}"
            }
            activeRoad.isNotEmpty() -> activeRoad
            s.active && s.isCruising -> "巡航中"
            else -> "实时巡航"
        }
        val detailLine = when {
            s.cameraDist > 0 && s.cameraSpeed > 0 ->
                "前方 ${s.cameraDist} 米测速 · 限速 ${s.cameraSpeed}"
            s.isNavigating && s.routeRemainMeters > 0 -> {
                val remD = AmapAutoBridge.formatDistance(s.routeRemainMeters)
                val remT = AmapAutoBridge.formatRemainTime(s.routeRemainSec)
                "剩余 $remD · 约 $remT"
            }
            (gpsProviderBound || netProviderBound) -> "GPS 巡航运行中"
            !isLocationServiceEnabled() -> "请开启手机位置服务（开启后自动刷新）"
            else -> "点击打开导航"
        }
        if (setTextIfChanged(tvCruiseRoad, roadLine)) changed = true
        if (setTextIfChanged(tvCruiseDetail, detailLine)) changed = true
        if (setTextIfChanged(tvFullMapSpeed, showSpeed.toString())) changed = true
        if (setTextIfChanged(tvFullMapRoad, roadLine)) changed = true
        if (setTextIfChanged(tvFullMapDetail, detailLine)) changed = true
        if (setTextIfChanged(
                tvMapHintPill,
                when {
                    s.isNavigating -> "导航中"
                    activeRoad.isNotEmpty() -> "巡航 · $activeRoad"
                    else -> "实时巡航"
                }
            )
        ) changed = true

        if (s.mapBitmap != null && s.mapBitmap !== lastLiveMapRef) {
            lastLiveMapRef = s.mapBitmap
            ivLiveMap?.setImageBitmap(s.mapBitmap)
            ivLiveMap?.visibility = View.VISIBLE
            changed = true
        }
        return changed
    }

    private fun refreshMediaUiInternal(): Boolean {
        var changed = false
        val snap = CarMediaListenerService.querySnapshot(outerContext)
        if (setTextIfChanged(tvCardSong, snap.title)) changed = true
        if (setTextIfChanged(tvCardArtist, snap.artist)) changed = true
        val lyricLine = when {
            snap.album.isNotEmpty() -> "专辑 · ${snap.album}"
            snap.isPlaying -> "正在播放 · ${snap.title}"
            !snap.hasPermission -> "请在手机开启「通知使用权」以同步歌名封面"
            else -> "打开音乐播放即可同步显示"
        }
        if (setTextIfChanged(tvCardLyric, lyricLine)) changed = true

        if (lastPlayState != snap.isPlaying) {
            lastPlayState = snap.isPlaying
            val playRes = if (snap.isPlaying) R.drawable.ic_media_pause_vec else R.drawable.ic_media_play_vec
            btnCardPlay?.setImageResource(playRes)
            btnBigPlay?.setImageResource(playRes)
            changed = true
        }

        if (setTextIfChanged(tvBigTitle, snap.title)) changed = true
        if (setTextIfChanged(tvBigArtist, if (snap.album.isNotEmpty()) "${snap.artist} · ${snap.album}" else snap.artist)) changed = true

        val artKey = if (snap.artwork != null) {
            "${snap.title}|${snap.artist}|${snap.album}|${snap.artwork.width}x${snap.artwork.height}"
        } else {
            ""
        }
        if (artKey != lastArtKey) {
            lastArtKey = artKey
            if (snap.artwork != null) {
                val scaled = try {
                    if (snap.artwork.width > 220 || snap.artwork.height > 220) {
                        Bitmap.createScaledBitmap(snap.artwork, 220, 220, true)
                    } else snap.artwork
                } catch (_: Throwable) {
                    snap.artwork
                }
                lastScaledCover = scaled
                ivCardCover?.setImageBitmap(scaled)
                ivBigCover?.setImageBitmap(scaled)
            } else {
                lastScaledCover = null
                ivCardCover?.setImageResource(R.drawable.ic_music_cover_vec)
                ivBigCover?.setImageResource(R.drawable.ic_music_cover_vec)
            }
            changed = true
        }

        val onMusicPage = (currentPage == PAGE_MUSIC)
        if (snap.durationMs > 0L) {
            val permille = ((snap.positionMs * 1000L) / snap.durationMs).toInt().coerceIn(0, 1000)
            val cardQuant = (permille / 5) * 5
            if (pbCardMusic?.progress != cardQuant) {
                pbCardMusic?.progress = cardQuant
                if (!onMusicPage) changed = true
            }
            if (onMusicPage) {
                if (pbBigMusic?.progress != permille) { pbBigMusic?.progress = permille; changed = true }
                if (setTextIfChanged(tvBigTimeL, fmtMs(snap.positionMs))) changed = true
                if (setTextIfChanged(tvBigTimeR, fmtMs(snap.durationMs))) changed = true
            }
        } else {
            if (pbCardMusic?.progress != 0) { pbCardMusic?.progress = 0; if (!onMusicPage) changed = true }
            if (onMusicPage) {
                if (pbBigMusic?.progress != 0) { pbBigMusic?.progress = 0; changed = true }
                if (setTextIfChanged(tvBigTimeL, "00:00")) changed = true
                if (setTextIfChanged(tvBigTimeR, if (snap.isPlaying) "播放中" else "00:00")) changed = true
            }
        }

        return changed
    }

    private fun fmtMs(ms: Long): String {
        val totalSec = (ms / 1000L).coerceAtLeast(0L)
        return String.format(Locale.US, "%02d:%02d", totalSec / 60L, totalSec % 60L)
    }

    /** 严格仅显示用户在手机端手动添加的车载应用 (不自动填充未勾选应用) */
    private fun collectCarApps(): List<Pair<String, String>> {
        val result = ArrayList<Pair<String, String>>(10)
        val seen = HashSet<String>()
        val pm = outerContext.packageManager

        for (pkg in AppSettings(outerContext).pinnedApps) {
            if (result.size >= 10) break
            if (isPkgInstalled(pkg) && seen.add(pkg)) {
                val lbl = try {
                    pm.getApplicationLabel(pm.getApplicationInfo(pkg, 0)).toString()
                } catch (_: Throwable) { pkg }
                result.add(pkg to lbl)
            }
        }
        return result
    }

    private fun makeCircleIconButton(resId: Int, bgHex: String, padPx: Int, onClick: () -> Unit): ImageView {
        return ImageView(context).apply {
            setImageResource(resId)
            scaleType = ImageView.ScaleType.FIT_CENTER
            setPadding(padPx, padPx, padPx, padPx)
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Color.parseColor(bgHex))
            }
            isClickable = true
            setOnClickListener { onClick() }
        }
    }

    private fun TextView.pxSize(spBase: Float) {
        setTextSize(TypedValue.COMPLEX_UNIT_PX, spBase * 1.35f * uiScale)
    }

    private fun makePillTextButton(text: String, bgHex: String, textColor: Int, sp: Float, heightPx: Int, onClick: () -> Unit): TextView {
        return TextView(context).apply {
            this.text = text
            pxSize(sp)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(textColor)
            gravity = Gravity.CENTER
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            background = roundBg(bgHex, heightPx)
            minHeight = heightPx
            setPadding(12, 4, 12, 4)
            isClickable = true
            setOnClickListener { onClick() }
        }
    }

    private fun solidCard(bgHex: String, borderHex: String, radiusPx: Int, strokePx: Int = 2): GradientDrawable {
        return GradientDrawable().apply {
            setColor(Color.parseColor(bgHex))
            setStroke(strokePx, Color.parseColor(borderHex))
            cornerRadius = radiusPx.toFloat()
        }
    }

    private fun roundBg(hex: String, radiusPx: Int): GradientDrawable {
        return GradientDrawable().apply {
            setColor(Color.parseColor(hex))
            cornerRadius = radiusPx.toFloat()
        }
    }

    private fun isPkgInstalled(pkg: String): Boolean {
        if (pkg.isBlank()) return false
        return try {
            outerContext.packageManager.getLaunchIntentForPackage(pkg) != null
        } catch (_: Throwable) {
            false
        }
    }

    private fun findFirstInstalled(pkgs: List<String>): String? {
        for (p in pkgs) {
            if (p.isNotBlank() && isPkgInstalled(p)) return p
        }
        return null
    }

    companion object {
        const val PAGE_HOME = 0
        const val PAGE_MUSIC = 1
        const val PAGE_APPS = 2
        const val PAGE_MAP = 3

        fun launchPackageOnDisplay(
            context: Context,
            pkg: String,
            displayId: Int,
            adbShellRunner: ((String) -> Boolean)?,
            forceColdStart: Boolean = false,
            onResult: (ok: Boolean, msg: String) -> Unit
        ) {
            val launch = context.packageManager.getLaunchIntentForPackage(pkg)
            if (launch == null) {
                onResult(false, "未安装应用: $pkg")
                return
            }
            val isAmapAuto = (pkg == AmapAutoBridge.PKG_AMAP_AUTO)
            val targetFlat = if (isAmapAuto) {
                "com.autonavi.amapauto/com.autonavi.amapauto.MainMapActivity"
            } else {
                launch.component?.flattenToShortString()
            }
            thread(name = "zcar-launch-app") {
                var ok = false
                if (targetFlat != null && adbShellRunner != null && displayId > Display.DEFAULT_DISPLAY) {
                    // 任何应用冷启动/切换均先清理手机 Display 0 残留任务，再严格指定 --display $displayId --windowingMode 1，绝不跳回手机!
                    val coldPrefix = if (forceColdStart) "am force-stop $pkg; sleep 0.25; " else ""
                    val cmd = "${coldPrefix}wm set-ignore-orientation-request -d $displayId true; " +
                        "am start --display $displayId --windowingMode 1 -f 0x10008000 -n $targetFlat"
                    ok = adbShellRunner(cmd)
                } else if (adbShellRunner == null) {
                    // 仅在无 USB ADB 隧道 (纯 Wi-Fi 模式) 下尝试 ActivityOptions 回退，有 USB ADB 时严禁回退到手机主屏
                    try {
                        val fallbackIntent = if (isAmapAuto) {
                            Intent().apply {
                                component = ComponentName(pkg, "com.autonavi.amapauto.MainMapActivity")
                                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
                            }
                        } else {
                            launch.apply {
                                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_MULTIPLE_TASK)
                            }
                        }
                        val opts = ActivityOptions.makeBasic()
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                            opts.launchDisplayId = displayId
                        }
                        context.startActivity(fallbackIntent, opts.toBundle())
                        ok = true
                    } catch (_: Throwable) {
                    }
                }
                onResult(
                    ok,
                    if (ok) "已启动至车机屏 #$displayId" else "启动失败"
                )
            }
        }
    }
}
