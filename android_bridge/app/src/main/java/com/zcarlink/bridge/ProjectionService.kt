package com.zcarlink.bridge

import android.Manifest
import android.annotation.SuppressLint
import android.app.ActivityManager
import android.app.KeyguardManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.ComponentCallbacks2
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.graphics.PixelFormat
import android.hardware.camera2.CameraManager
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.hardware.usb.UsbManager
import android.media.ImageReader
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.wifi.WifiManager
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.telephony.CellSignalStrengthLte
import android.telephony.CellSignalStrengthNr
import android.telephony.SubscriptionManager
import android.telephony.TelephonyManager
import android.view.Display
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/**
 * Android 10~17 录屏、投屏与息屏保活前台服务 (防闪退加固版):
 *   - 严格使用 START_NOT_STICKY 防止 Android 14~17 空 Intent 重启触发 FGS SecurityException
 *   - 绝不在主线程 (BroadcastReceiver) 执行任何网络 IO (彻底根除 NetworkOnMainThreadException)
 *   - 严格边界校验 ImageReader 像素拷贝 + AtomicBoolean 丢帧背压保护 + 线程安全资源释放
 */
class ProjectionService : Service() {

    companion object {
        const val EXTRA_RESULT_CODE = "result_code"
        const val EXTRA_RESULT_DATA = "result_data"
        const val EXTRA_MODE = "transport_mode"
        const val EXTRA_HOST = "host"
        const val EXTRA_PORT = "port"
        const val EXTRA_INDEPENDENT = "independent_car"

        const val MODE_TCP = "tcp"
        const val MODE_USB_AOA = "usb_aoa"
        const val MODE_USB_ADB = "usb_adb"

        const val ACTION_STOP_SERVICE = "com.zcarlink.bridge.ACTION_STOP_PROJECTION"
        const val ACTION_ENTER_BLACK_SCREEN = "com.zcarlink.bridge.ACTION_ENTER_BLACK_SCREEN"
        const val ACTION_STATE_CHANGED = "com.zcarlink.bridge.PROJECTION_STATE"
        const val EXTRA_RUNNING = "running"
        const val EXTRA_STATUS_MSG = "status_msg"

        @Volatile var isRunning = false
            private set
        @Volatile var currentStatusText = "未连接"
            private set

        private const val CHANNEL_ID = "zcarlink_proj"
        private const val NOTIF_ID = 1001
    }

    private var projection: MediaProjection? = null
    private var virtualDisplay: VirtualDisplay? = null
    private var carPresentation: CarPlayPresentation? = null
    private var imageReader: ImageReader? = null
    private var captureThread: HandlerThread? = null
    private var captureHandlerRef: Handler? = null
    private var cockpitRgb565: ShortArray = ShortArray(0)
    private var lastThirdPartyRgb565: ShortArray = ShortArray(0)
    @Volatile private var hasValidThirdPartyFrame = false
    private var client: ProtocolClient? = null
    private var aoaConn: UsbTransportManager.AoaConnection? = null
    private var currentMode = MODE_TCP
    @Volatile private var independentMode = false
    @Volatile private var carDisplayId = Display.DEFAULT_DISPLAY
    @Volatile private var carWidth = 736
    @Volatile private var carHeight = 480
    @Volatile private var amapAutoColdStartedDisplayId = -1
    @Volatile private var lastCarAppPkg: String? = null
    @Volatile private var lastCarAppLabel: String = ""
    private val launchedCarPackages = java.util.concurrent.CopyOnWriteArraySet<String>()
    @Volatile private var instantResumeFallbackUsed = false
    @Volatile private var thirdPartyOnCarDisplay = false
    @Volatile private var thirdPartyStackDirty = false
    @Volatile private var lastBackInThirdPartyMs = 0L
    @Volatile private var rapidBackPressCount = 0
    @Volatile private var pendingLaunchPkg: String? = null
    @Volatile private var pendingLaunchStartMs = 0L
    @Volatile private var pendingLaunchToken = 0
    private val preLaunchFingerprint = IntArray(64)
    @Volatile private var hasPreLaunchFingerprint = false
    @Volatile private var blackFrameWatchStartMs = 0L
    @Volatile private var consecutiveBlackFrames = 0
    @Volatile private var mapPausedByKeyguard = false
    @Volatile private var lastValidThirdPartyFrameMs = 0L
    @Volatile private var lastUserInputMs = 0L
    private val cockpitFramePending = AtomicBoolean(false)
    private val mainHandler = Handler(Looper.getMainLooper())
    private var adbTouchDownX = 0
    private var adbTouchDownY = 0
    private var adbTouchDownMs = 0L

    private var cpuWakeLock: PowerManager.WakeLock? = null
    private var wifiLock: WifiManager.WifiLock? = null
    @Volatile private var heartbeatActive = false
    @Volatile private var stopping = false
    @Volatile private var cameraInUse = false
    @Volatile private var cameraCooldownUntilMs = 0L
    @Volatile private var lastCameraTrimMs = 0L
    private val isEncodingFrame = AtomicBoolean(false)

    /** 零权限监听手机相机打开/关闭，拍照及 HDR 后处理期间主动安全让出 MediaCodec、内存与 CPU，防止小米相机「照片一直在处理」及断连 */
    private val cameraAvailabilityCb = object : CameraManager.AvailabilityCallback() {
        override fun onCameraUnavailable(cameraId: String) {
            val now = System.currentTimeMillis()
            cameraInUse = true
            cameraCooldownUntilMs = now + 8000L
            // 小米多摄启动会瞬间连续回调多颗镜头 ID，做 2 秒防抖避免重复回收抖动
            if (now - lastCameraTrimMs >= 2000L) {
                lastCameraTrimMs = now
                try { client?.trimMemory() } catch (_: Throwable) {}
                try { carPresentation?.trimMemory() } catch (_: Throwable) {}
                try { CarAppCatalog.invalidateCache() } catch (_: Throwable) {}
            }
        }

        override fun onCameraAvailable(cameraId: String) {
            cameraInUse = false
            cameraCooldownUntilMs = System.currentTimeMillis() + 3500L
        }
    }

    private val serviceReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            when (intent?.action) {
                UsbManager.ACTION_USB_ACCESSORY_DETACHED -> {
                    if (currentMode == MODE_USB_AOA) stopSelf()
                }
                Intent.ACTION_SCREEN_OFF -> {
                    // 手机息屏/锁屏绝不强行退出正在运行的车机地图！
                    // 若开启了蓝牙解锁/延迟锁屏，高德车机版会继续实时渲染；若系统强行盖上锁屏时钟层，
                    // 由帧内容检测或延迟守卫自动无感切入全屏离屏实时地图 (PAGE_MAP)，既不退回主页也不露锁屏灰屏！
                    if (isRunning && !stopping && independentMode && thirdPartyOnCarDisplay) {
                        val screenOffAt = System.currentTimeMillis()
                        mainHandler.postDelayed({
                            if (!stopping && independentMode && thirdPartyOnCarDisplay &&
                                isKeyguardActuallyLocked() && lastValidThirdPartyFrameMs < screenOffAt
                            ) {
                                handleKeyguardCoveredThirdParty()
                            }
                        }, 1100L)
                    }
                }
                Intent.ACTION_SCREEN_ON -> {
                    if (isRunning && !stopping) {
                        val c = client
                        if (c != null) {
                            thread(name = "zcar-wake-hb") { sendPhoneStatusHeartbeat(c) }
                        }
                        if (independentMode && !thirdPartyOnCarDisplay) {
                            scheduleCockpitFrame(force = true)
                        }
                    }
                }
                Intent.ACTION_USER_PRESENT -> {
                    if (isRunning && !stopping) {
                        val c = client
                        if (c != null) {
                            thread(name = "zcar-unlock-hb") { sendPhoneStatusHeartbeat(c) }
                        }
                        // 手机解锁后，若之前因系统锁屏遮挡自动转入了全屏离屏地图，立即自动无缝恢复高德车机全屏!
                        if (independentMode && mapPausedByKeyguard && !thirdPartyOnCarDisplay &&
                            carPresentation?.currentPage == CarPlayPresentation.PAGE_MAP
                        ) {
                            mapPausedByKeyguard = false
                            val restorePkg = lastCarAppPkg ?: AmapAutoBridge.PKG_AMAP_AUTO
                            val restoreLbl = lastCarAppLabel.ifEmpty { "导航" }
                            mainHandler.postDelayed({
                                if (!stopping && !isKeyguardActuallyLocked()) {
                                    launchAppOnIndependentDisplay(restorePkg, restoreLbl)
                                }
                            }, 250L)
                        }
                    }
                }
            }
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        val filter = IntentFilter().apply {
            addAction(UsbManager.ACTION_USB_ACCESSORY_DETACHED)
            addAction(Intent.ACTION_SCREEN_OFF)
            addAction(Intent.ACTION_SCREEN_ON)
            addAction(Intent.ACTION_USER_PRESENT)
        }
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(serviceReceiver, filter, RECEIVER_EXPORTED)
            } else {
                registerReceiver(serviceReceiver, filter)
            }
        } catch (_: Throwable) {
        }
        try {
            val cm = getSystemService(CAMERA_SERVICE) as? CameraManager
            cm?.registerAvailabilityCallback(cameraAvailabilityCb, mainHandler)
        } catch (_: Throwable) {
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val settings = AppSettings(this)
        if (intent?.action == ACTION_STOP_SERVICE) {
            settings.activeIndependentSession = false
            stopSelf()
            return START_NOT_STICKY
        }
        if (intent?.action == ACTION_ENTER_BLACK_SCREEN) {
            if (isRunning && !stopping) {
                BlackScreenActivity.launch(this)
            }
            return if (independentMode) START_REDELIVER_INTENT else START_NOT_STICKY
        }

        // 若因手机打开高像素相机导致系统内存清理重启了本服务，自动按持久化的独立车机模式无缝恢复监听!
        if (intent == null) {
            if (!settings.activeIndependentSession) {
                stopSelf()
                return START_NOT_STICKY
            }
        }

        val useIndependent = intent?.getBooleanExtra(EXTRA_INDEPENDENT, false) ?: true
        val resultCode = intent?.getIntExtra(EXTRA_RESULT_CODE, -1) ?: -1
        val resultData = if (intent != null) {
            try {
                if (Build.VERSION.SDK_INT >= 33) {
                    intent.getParcelableExtra(EXTRA_RESULT_DATA, Intent::class.java)
                } else {
                    @Suppress("DEPRECATION")
                    intent.getParcelableExtra(EXTRA_RESULT_DATA)
                }
            } catch (_: Throwable) {
                null
            }
        } else {
            null
        }

        // 仅镜像模式需要 MediaProjection token；独立车机模式无需录屏弹窗，手机车机完全互不影响
        if (!useIndependent && (resultData == null || resultCode == 0)) {
            notifyState(false, "未获得屏幕录制授权")
            stopSelf()
            return START_NOT_STICKY
        }

        // 清理上一次未结束的会话，防止重复启动泄漏 VirtualDisplay/ImageReader
        releaseActiveSession()
        stopping = false
        independentMode = useIndependent
        settings.activeIndependentSession = useIndependent
        thirdPartyOnCarDisplay = false
        carDisplayId = Display.DEFAULT_DISPLAY
        amapAutoColdStartedDisplayId = -1
        lastCarAppPkg = null
        lastCarAppLabel = ""
        thirdPartyStackDirty = false
        lastBackInThirdPartyMs = 0L
        rapidBackPressCount = 0
        pendingLaunchPkg = null
        pendingLaunchToken++
        hasPreLaunchFingerprint = false
        instantResumeFallbackUsed = false
        hasValidThirdPartyFrame = false
        mapPausedByKeyguard = false
        lastValidThirdPartyFrameMs = 0L

        currentMode = intent?.getStringExtra(EXTRA_MODE) ?: MODE_USB_ADB
        val host = intent?.getStringExtra(EXTRA_HOST) ?: settings.lastHost
        val port = intent?.getIntExtra(EXTRA_PORT, settings.lastPort) ?: settings.lastPort

        val notifText = when {
            independentMode -> "车机互联运行中"
            currentMode == MODE_USB_AOA -> "USB AOA 投屏中 · 息屏保活已开启"
            currentMode == MODE_USB_ADB -> "USB ADB 有线投屏中 · 息屏保活已开启"
            else -> "WinCE 6 车机互联中 · 息屏保活已开启"
        }
        if (!startForegroundSafe(notifText, forMediaProjection = !independentMode)) {
            notifyState(false, "前台服务启动被系统拦截，请检查通知权限后重试")
            stopSelf()
            return START_NOT_STICKY
        }

        if (settings.screenOffKeepAlive) {
            acquireKeepAliveLocks()
        }

        val ht = HandlerThread("zcar-capture").apply { start() }
        captureThread = ht
        val capHandler = Handler(ht.looper)
        captureHandlerRef = capHandler

        if (!independentMode) {
            val proj = try {
                val mpm = getSystemService(MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
                mpm.getMediaProjection(resultCode, resultData!!)
            } catch (t: Throwable) {
                notifyState(false, "录屏授权已失效: ${t.message}")
                stopSelf()
                return START_NOT_STICKY
            }

            if (proj == null) {
                notifyState(false, "无法初始化录屏实例")
                stopSelf()
                return START_NOT_STICKY
            }
            projection = proj

            try {
                proj.registerCallback(object : MediaProjection.Callback() {
                    override fun onStop() {
                        if (!stopping) {
                            notifyState(false, "系统已停止屏幕共享")
                            stopSelf()
                        }
                    }
                }, capHandler)
            } catch (_: Throwable) {
            }
        }

        val initStatus = when (currentMode) {
            MODE_USB_AOA -> "正在建立 USB AOA 连接..."
            MODE_USB_ADB -> "正在启动 USB ADB 有线监听 (127.0.0.1:$port)..."
            else -> "正在连接 $host:$port ..."
        }
        notifyState(true, initStatus)

        thread(name = "zcar-connect") {
            try {
                val overrideRes = settings.resolveOverrideResolution()
                var captureStarted = false
                var cleanedGlobalFlag = false

                while (!stopping) {
                    val disconnectedLatch = java.util.concurrent.CountDownLatch(1)
                    val c = ProtocolClient(
                        onTouch = { act, x, y ->
                            lastUserInputMs = System.currentTimeMillis()
                            val w = overrideRes?.first ?: client?.targetWidth ?: 800
                            val h = overrideRes?.second ?: client?.targetHeight ?: 480
                            try {
                                val pres = carPresentation
                                if (independentMode && !thirdPartyOnCarDisplay && pres != null) {
                                    pres.dispatchCarTouch(act, x.toFloat(), y.toFloat())
                                } else if (independentMode && thirdPartyOnCarDisplay && client?.supportsAdbShell == true) {
                                    handleAdbShellTouch(act, x, y, w, h, carDisplayId)
                                } else {
                                    val targetDisp = if (independentMode) carDisplayId else Display.DEFAULT_DISPLAY
                                    TouchAccessibilityService.dispatchTouchUnified(this@ProjectionService, act, x, y, w, h, targetDisp)
                                }
                            } catch (_: Throwable) {}
                        },
                        onKey = { key ->
                            lastUserInputMs = System.currentTimeMillis()
                            try {
                                handleCarPlayKey(key, settings)
                            } catch (_: Throwable) {}
                        },
                        onLog = { msg ->
                            if (isRunning && !stopping) notifyState(true, msg)
                        },
                        onDisconnected = {
                            heartbeatActive = false
                            BlackScreenActivity.closeIfOpen(this@ProjectionService)
                            disconnectedLatch.countDown()
                            if (!stopping && currentMode != MODE_USB_ADB) {
                                notifyState(false, "与车机连接已断开，请检查网络或重新连接")
                                stopSelf()
                            }
                        }
                    )
                    c.hwEncodeEnabled = AppSettings(this).hwVideoEncode
                    client = c

                    val ok = when (currentMode) {
                        MODE_USB_AOA -> {
                            val acc = UsbTransportManager.findConnectedAccessory(this)
                            val conn = if (acc != null) UsbTransportManager.openAccessory(this, acc) else null
                            if (conn != null) {
                                aoaConn = conn
                                c.connectStream(conn.input, conn.output, "USB AOA (${conn.accessoryName})") {
                                    conn.close()
                                }
                            } else {
                                false
                            }
                        }
                        MODE_USB_ADB -> {
                            c.acceptLoopback(
                                port = port,
                                timeoutMs = 180000,
                                isStopping = { stopping },
                                onWaiting = {
                                    notifyState(
                                        true,
                                        if (captureStarted) "USB 通道重连中，正在自动恢复车机画面..."
                                        else "USB ADB 就绪 (等待车机接入 · 请确保已开 USB 调试并点允许)"
                                    )
                                }
                            )
                        }
                        else -> {
                            c.connect(host, port)
                        }
                    }

                    if (ok && !stopping) {
                        // 动态等待 HELLO_ACK 到位 (USB ADB 通常 15ms 完成，较固定 sleep 200ms 更快更稳)
                        var waited = 0
                        while (c.headUnitCaps == 0 && waited < 500 && c.isConnected && !stopping) {
                            Thread.sleep(20)
                            waited += 20
                        }
                        if (stopping || !c.isConnected) {
                            if (currentMode == MODE_USB_ADB) continue else break
                        }
                        val finalW = (overrideRes?.first ?: c.targetWidth).coerceIn(320, 1280)
                        val finalH = (overrideRes?.second ?: c.targetHeight).coerceIn(240, 800)
                        carWidth = finalW
                        carHeight = finalH
                        val finalFps = minOf(settings.maxFps, c.targetFps).coerceIn(15, 60)
                        val modeTag = when (currentMode) {
                            MODE_USB_AOA -> "USB AOA"
                            MODE_USB_ADB -> "USB ADB 有线"
                            else -> host
                        }
                        val keepTag = if (settings.screenOffKeepAlive) " · 息屏保活" else ""
                        notifyState(true, "已自适应连接 ($modeTag) · ${finalW}×${finalH}@${finalFps}fps$keepTag")
                        c.resetPrevFrame()
                        startHeartbeatLoop(c)
                        if (currentMode == MODE_USB_ADB) startUsbAdbIdleTicker(c)
                        if (!captureStarted) {
                            captureStarted = true
                            startCapture(finalW, finalH, finalFps, capHandler)
                        } else if (independentMode && !thirdPartyOnCarDisplay) {
                            scheduleCockpitFrame(force = true)
                        } else if (independentMode && thirdPartyOnCarDisplay) {
                            resendCachedThirdPartyFrame()
                        }
                        // 若开启了「连上后自动黑屏省电」，4 秒后自动切手机纯黑 OLED 熄屏 (车机原厂高德直用不锁屏!)
                        if (independentMode && settings.autoBlackScreen) {
                            mainHandler.postDelayed({
                                if (isRunning && !stopping && c.isConnected && !isKeyguardActuallyLocked()) {
                                    BlackScreenActivity.launch(this@ProjectionService)
                                }
                            }, 4000L)
                        }
                        // 放行高德车机版 (targetSdk=24) 在副屏运行，同时确保手机主屏 Display 0 旋转策略始终正常
                        if (!cleanedGlobalFlag && c.supportsAdbShell) {
                            cleanedGlobalFlag = true
                            c.sendAdbShell(
                                "settings put global enable_non_resizable_multi_window 1; " +
                                    "wm set-ignore-orientation-request -d 0 false; " +
                                    "wm fixed-to-user-rotation -d 0 default; " +
                                    "wm user-rotation -d 0 free; " +
                                    "settings delete global force_resizable_activities"
                            )
                        }
                        // USB ADB 模式在当前连接存活期间阻塞等待，若短暂抖动自动无缝重连
                        if (currentMode == MODE_USB_ADB) {
                            disconnectedLatch.await()
                            if (stopping) break
                            Thread.sleep(250)
                            continue
                        } else {
                            break
                        }
                    } else if (!stopping) {
                        notifyState(
                            false,
                            if (currentMode == MODE_USB_ADB) "等待车机 USB ADB 超时，请确认数据线已插好且车机已启动 ZCarlink"
                            else "连接车机失败，请检查车机 IP/热点/USB 是否就绪"
                        )
                        stopSelf()
                        break
                    } else {
                        break
                    }
                }
            } catch (t: Throwable) {
                if (!stopping) {
                    notifyState(false, "投屏连接异常: ${t.message}")
                    stopSelf()
                }
            }
        }

        // 独立车机模式不依赖一次性 MediaProjection 令牌，返回 START_REDELIVER_INTENT 防止手机打开相机触发内存清理后服务不自愈!
        return if (independentMode) START_REDELIVER_INTENT else START_NOT_STICKY
    }

    /** 响应手机打开高像素相机等高内存场景：第一时间主动安全瘦身释放瓦片与应用图标缓存，避免被 MIUI LMKD 挤掉 */
    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_MODERATE) {
            try { client?.trimMemory() } catch (_: Throwable) {}
            try { carPresentation?.trimMemory() } catch (_: Throwable) {}
            try { CarAppCatalog.invalidateCache() } catch (_: Throwable) {}
        }
    }

    private fun acquireKeepAliveLocks() {
        try {
            if (cpuWakeLock == null) {
                val pm = getSystemService(POWER_SERVICE) as PowerManager
                cpuWakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "ZCarlink::KeepAliveCpu").apply {
                    setReferenceCounted(false)
                    acquire(12 * 60 * 60 * 1000L)
                }
            }
        } catch (_: Throwable) {}

        try {
            if (wifiLock == null) {
                val wm = applicationContext.getSystemService(WIFI_SERVICE) as WifiManager
                val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                    WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                } else {
                    @Suppress("DEPRECATION")
                    WifiManager.WIFI_MODE_FULL_HIGH_PERF
                }
                wifiLock = wm.createWifiLock(mode, "ZCarlink::KeepAliveWifi").apply {
                    setReferenceCounted(false)
                    acquire()
                }
            }
        } catch (_: Throwable) {}
    }

    private fun releaseKeepAliveLocks() {
        try {
            if (cpuWakeLock?.isHeld == true) cpuWakeLock?.release()
        } catch (_: Throwable) {}
        cpuWakeLock = null

        try {
            if (wifiLock?.isHeld == true) wifiLock?.release()
        } catch (_: Throwable) {}
        wifiLock = null
    }

    /** USB ADB 模式: 画面静止时每 20ms 发送空闲节拍，极致降低车机触控回传延迟 */
    private fun startUsbAdbIdleTicker(c: ProtocolClient) {
        thread(name = "zcar-adb-idle", priority = (Thread.NORM_PRIORITY + 2).coerceAtMost(Thread.MAX_PRIORITY)) {
            while (heartbeatActive && !stopping && c.isConnected) {
                try {
                    Thread.sleep(20L)
                    if (System.currentTimeMillis() - c.lastTxMs >= 20L) {
                        c.sendIdlePing()
                    }
                } catch (_: Throwable) {
                    break
                }
            }
        }
    }

    private fun handleAdbShellTouch(action: Int, x: Int, y: Int, w: Int, h: Int, displayId: Int) {
        val tx = x.coerceIn(0, w.coerceAtLeast(1) - 1)
        val ty = y.coerceIn(0, h.coerceAtLeast(1) - 1)
        when (action) {
            0 -> {
                adbTouchDownX = tx
                adbTouchDownY = ty
                adbTouchDownMs = System.currentTimeMillis()
            }
            2 -> {
                val dx = (tx - adbTouchDownX).toDouble()
                val dy = (ty - adbTouchDownY).toDouble()
                val dist = kotlin.math.hypot(dx, dy)
                val cmd = if (dist < 16.0) {
                    "input -d $displayId tap $tx $ty"
                } else {
                    val dur = (System.currentTimeMillis() - adbTouchDownMs).coerceIn(60L, 450L)
                    "input -d $displayId swipe $adbTouchDownX $adbTouchDownY $tx $ty $dur"
                }
                client?.sendAdbShell(cmd)
            }
        }
    }

    private fun handleCarPlayKey(key: Int, settings: AppSettings) {
        if (!independentMode) {
            TouchAccessibilityService.dispatchKeyUnified(this, key, Display.DEFAULT_DISPLAY)
            return
        }
        when (key) {
            1 -> {
                // 主页键: 立即切回离屏无损 P1/P2 分屏主页
                pendingLaunchPkg = null
                pendingLaunchToken++
                mapPausedByKeyguard = false
                returnToCockpitHome(resetDiff = true)
            }
            2 -> {
                // 返回键: 标记副屏任务栈已变动 (防止误用旧缓存错跳上一应用)；连续点击直接干净退回 ZCarlink+ 主页，不再露出底层旧应用!
                if (thirdPartyOnCarDisplay) {
                    val now = System.currentTimeMillis()
                    rapidBackPressCount = if (now - lastBackInThirdPartyMs <= 2000L) rapidBackPressCount + 1 else 1
                    lastBackInThirdPartyMs = now
                    thirdPartyStackDirty = true
                    hasValidThirdPartyFrame = false

                    val isNav = isNavPackage(lastCarAppPkg)
                    val exitThreshold = if (isNav) 2 else 3
                    if (rapidBackPressCount >= exitThreshold) {
                        rapidBackPressCount = 0
                        lastCarAppPkg = null
                        amapAutoColdStartedDisplayId = -1
                        returnToCockpitHome(resetDiff = true)
                    } else if (client?.sendAdbShell("input -d $carDisplayId keyevent 4") != true) {
                        TouchAccessibilityService.dispatchKeyUnified(this, 2, carDisplayId)
                    }
                } else if (carPresentation?.currentPage != CarPlayPresentation.PAGE_HOME) {
                    mapPausedByKeyguard = false
                    carPresentation?.showHomePage()
                }
            }
            10 -> {
                // 导航键: 手机解锁/蓝牙免锁时直达高德车机版；锁屏时立即打开全屏离屏实时地图 (绝不失效!)
                val nav = firstInstalledPkg(
                    listOf(
                        settings.preferredNaviPackage,
                        "com.autonavi.amapauto",
                        "com.autonavi.minimap",
                        "com.baidu.BaiduMap",
                        "com.tencent.map"
                    )
                )
                if (nav != null) {
                    launchAppOnIndependentDisplay(nav, "导航")
                } else {
                    openFullScreenCockpitMap(rememberLockHandoff = false)
                }
            }
            11 -> {
                // 音乐键: 切到离屏无损全屏音乐界面
                pendingLaunchPkg = null
                pendingLaunchToken++
                mapPausedByKeyguard = false
                thirdPartyOnCarDisplay = false
                blackFrameWatchStartMs = 0L
                consecutiveBlackFrames = 0
                carPresentation?.showMusicPage()
                scheduleCockpitFrame(force = true)
            }
            12 -> {
                // 全部应用网格键
                pendingLaunchPkg = null
                pendingLaunchToken++
                mapPausedByKeyguard = false
                thirdPartyOnCarDisplay = false
                blackFrameWatchStartMs = 0L
                consecutiveBlackFrames = 0
                carPresentation?.showAppsPage()
                scheduleCockpitFrame(force = true)
            }
            99 -> {
                // 车机端主动点击「退出」：趁 USB ADB 隧道尚存活，先终止副屏上的高德车机等应用，彻底防止断开后回弹到手机主屏!
                pendingLaunchPkg = null
                pendingLaunchToken++
                BlackScreenActivity.closeIfOpen(this)
                cleanupCarDisplayAppsOverAdb(client)
                thirdPartyOnCarDisplay = false
                lastCarAppPkg = null
                amapAutoColdStartedDisplayId = -1
            }
            else -> TouchAccessibilityService.dispatchKeyUnified(this, key, carDisplayId)
        }
    }

    private fun isKeyguardActuallyLocked(): Boolean {
        return try {
            val km = getSystemService(KEYGUARD_SERVICE) as KeyguardManager
            km.isKeyguardLocked
        } catch (_: Throwable) {
            false
        }
    }

    private fun isNavPackage(pkg: String?): Boolean {
        if (pkg.isNullOrBlank()) return false
        return pkg == AmapAutoBridge.PKG_AMAP_AUTO ||
            pkg == "com.autonavi.minimap" ||
            pkg == "com.baidu.BaiduMap" ||
            pkg == "com.tencent.map" ||
            pkg.contains("map", ignoreCase = true) ||
            pkg.contains("navi", ignoreCase = true)
    }

    private fun isMusicPackage(pkg: String?): Boolean {
        if (pkg.isNullOrBlank()) return false
        return pkg.contains("music", ignoreCase = true) ||
            pkg.contains("spotify", ignoreCase = true) ||
            pkg.contains("kugou", ignoreCase = true) ||
            pkg.contains("kuwo", ignoreCase = true) ||
            pkg.contains("luna", ignoreCase = true)
    }

    private fun openFullScreenCockpitMap(rememberLockHandoff: Boolean) {
        thirdPartyOnCarDisplay = false
        blackFrameWatchStartMs = 0L
        consecutiveBlackFrames = 0
        if (rememberLockHandoff) mapPausedByKeyguard = true
        client?.resetPrevFrame()
        carPresentation?.showMapPage()
        scheduleCockpitFrame(force = true)
    }

    /** 检测到系统锁屏时钟层 (19:56 🔒) 遮挡副屏时，按当前应用类型无感切至对应全屏离屏界面，绝不退出地图也绝不露锁屏页 */
    private fun handleKeyguardCoveredThirdParty() {
        val pkg = lastCarAppPkg
        when {
            isNavPackage(pkg) || pkg == null -> {
                openFullScreenCockpitMap(rememberLockHandoff = true)
                notifyState(true, "锁屏保持全屏实时地图运行 · 解锁后自动切回高德车机")
            }
            isMusicPackage(pkg) -> {
                thirdPartyOnCarDisplay = false
                blackFrameWatchStartMs = 0L
                consecutiveBlackFrames = 0
                mapPausedByKeyguard = false
                client?.resetPrevFrame()
                carPresentation?.showMusicPage()
                scheduleCockpitFrame(force = true)
            }
            else -> {
                returnToCockpitHome(resetDiff = true)
            }
        }
    }

    /**
     * 快速检测 VirtualDisplay 帧是否已被 Android/MIUI 锁屏时钟覆盖层 (19:56 🔒 单色灰/黑背景) 遮挡:
     *   仅在 isKeyguardActuallyLocked()==true 时调用；先 O(1) 比对四角，一致后再全图抽样，0 误判真实地图!
     */
    private fun isKeyguardOverlayFrame(buf: ShortArray, w: Int, h: Int): Boolean {
        if (w < 64 || h < 64 || buf.size < w * h) return false
        val c0 = buf[12 * w + 12].toInt() and 0xFFFF
        val r0 = (c0 ushr 11) and 0x1F
        val g0 = (c0 ushr 5) and 0x3F
        val b0 = c0 and 0x1F
        fun nearCorner(px: Int): Boolean {
            val r = (px ushr 11) and 0x1F
            val g = (px ushr 5) and 0x3F
            val b = px and 0x1F
            return kotlin.math.abs(r - r0) <= 2 && kotlin.math.abs(g - g0) <= 3 && kotlin.math.abs(b - b0) <= 2
        }
        if (!nearCorner(buf[12 * w + (w - 13)].toInt() and 0xFFFF)) return false
        if (!nearCorner(buf[(h - 13) * w + 12].toInt() and 0xFFFF)) return false
        if (!nearCorner(buf[(h - 13) * w + (w - 13)].toInt() and 0xFFFF)) return false

        var total = 0
        var same = 0
        val stepY = (h / 18).coerceAtLeast(1)
        val stepX = (w / 20).coerceAtLeast(1)
        var y = 8
        while (y < h - 8) {
            val row = y * w
            var x = 8
            while (x < w - 8) {
                total++
                if (nearCorner(buf[row + x].toInt() and 0xFFFF)) same++
                x += stepX
            }
            y += stepY
        }
        return total > 0 && same * 100 >= total * 90
    }

    private fun returnToCockpitHome(resetDiff: Boolean = false) {
        thirdPartyOnCarDisplay = false
        blackFrameWatchStartMs = 0L
        consecutiveBlackFrames = 0
        if (resetDiff) client?.resetPrevFrame()
        carPresentation?.showHomePage()
        scheduleCockpitFrame(force = true)
    }

    private fun scheduleCockpitFrame(force: Boolean = false) {
        if (stopping || !independentMode || thirdPartyOnCarDisplay) return
        val h = captureHandlerRef ?: return
        if (!force && !cockpitFramePending.compareAndSet(false, true)) return
        h.postDelayed({
            cockpitFramePending.set(false)
            if (stopping || !independentMode || thirdPartyOnCarDisplay) return@postDelayed
            val pres = carPresentation ?: return@postDelayed
            val c = client ?: return@postDelayed
            if (!c.isConnected) return@postDelayed
            if (!isEncodingFrame.compareAndSet(false, true)) {
                // 若正在发上一帧，20ms 后自动补发，绝不吞掉页面切换/按钮点击重绘!
                h.postDelayed({ scheduleCockpitFrame(force = force) }, 20L)
                return@postDelayed
            }
            try {
                val need = carWidth * carHeight
                if (cockpitRgb565.size != need) cockpitRgb565 = ShortArray(need)
                if (pres.renderToRgb565(cockpitRgb565, force)) {
                    // 驾驶舱优先 100% 无损 Tile-RLE (超 88KB 复杂地图首帧走 Q85 秒显 + 220ms 后自动无损锐化)
                    c.sendFrameRgb565Delta(cockpitRgb565, carWidth, carHeight, preferLossless = true)
                }
            } finally {
                isEncodingFrame.set(false)
            }
        }, if (force) 0L else 12L)
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        // 划掉主 App 卡片时保持车机连接不断开
    }

    private fun firstInstalledPkg(pkgs: List<String>): String? {
        for (p in pkgs) {
            if (p.isNotBlank()) {
                try {
                    if (packageManager.getLaunchIntentForPackage(p) != null) return p
                } catch (_: Throwable) {}
            }
        }
        return null
    }

    /** 秒切或 USB 重连回第三方应用 (高德车机) 时立即补发缓存帧，静止状态也 0ms 瞬显不黑屏 */
    private fun resendCachedThirdPartyFrame() {
        val h = captureHandlerRef ?: return
        h.post {
            if (stopping || !independentMode || !thirdPartyOnCarDisplay || !hasValidThirdPartyFrame) return@post
            val c = client ?: return@post
            if (!c.isConnected) return@post
            val need = carWidth * carHeight
            if (lastThirdPartyRgb565.size != need) return@post
            if (!isEncodingFrame.compareAndSet(false, true)) {
                h.postDelayed({ resendCachedThirdPartyFrame() }, 20L)
                return@post
            }
            try {
                c.sendFrameRgb565Delta(lastThirdPartyRgb565, carWidth, carHeight, preferLossless = false)
            } finally {
                isEncodingFrame.set(false)
            }
        }
    }

    private fun launchAppOnIndependentDisplay(pkg: String, label: String, forceFreshLaunch: Boolean = false) {
        val did = carDisplayId
        if (did <= Display.DEFAULT_DISPLAY) return
        // 系统锁屏密码生效期间，点击侧边栏地图/导航不再无响应，立即打开全屏离屏实时地图 (支持缩放与高德 TBT)，解锁自动还原高德车机!
        if (isKeyguardActuallyLocked()) {
            when {
                isNavPackage(pkg) -> {
                    lastCarAppPkg = pkg
                    lastCarAppLabel = label
                    openFullScreenCockpitMap(rememberLockHandoff = true)
                    notifyState(true, "锁屏全屏实时地图已开启 · 解锁后自动切回 $label")
                }
                isMusicPackage(pkg) -> {
                    mapPausedByKeyguard = false
                    thirdPartyOnCarDisplay = false
                    blackFrameWatchStartMs = 0L
                    consecutiveBlackFrames = 0
                    carPresentation?.showMusicPage()
                    scheduleCockpitFrame(force = true)
                }
                else -> {
                    notifyState(true, "手机已锁屏，解锁后即可打开 $label")
                }
            }
            return
        }
        mapPausedByKeyguard = false
        // 已在车机屏前台运行同一应用且未触发过返回键：重复点侧边栏地图/应用按钮直接忽略，绝不再次触发 am start 跳回手机!
        if (!forceFreshLaunch && !thirdPartyStackDirty && thirdPartyOnCarDisplay && lastCarAppPkg == pkg) {
            return
        }
        // 已在当前车机虚拟屏启动过该应用、刚切回离屏主页且未触发过返回退出：立即补发缓存帧 0ms 秒切，100% 不跳手机!
        if (!forceFreshLaunch && !thirdPartyStackDirty && !thirdPartyOnCarDisplay && lastCarAppPkg == pkg && amapAutoColdStartedDisplayId == did) {
            instantResumeFallbackUsed = false
            consecutiveBlackFrames = 0
            blackFrameWatchStartMs = System.currentTimeMillis() + 650L
            thirdPartyOnCarDisplay = true
            client?.resetPrevFrame()
            resendCachedThirdPartyFrame()
            notifyState(true, "$label 秒切恢复车机屏 #$did")
            return
        }
        val adbRunner: ((String) -> Boolean)? = if (client?.supportsAdbShell == true) {
            { cmd -> client?.sendAdbShell(cmd) == true }
        } else {
            null
        }
        val isAmapAuto = (pkg == AmapAutoBridge.PKG_AMAP_AUTO)
        // 启动前进入零闪屏观察门控：吸收 0~480ms 内 am force-stop 露出的第二个底层应用 (如 Spotify)，等目标新应用真实首帧绘出后再切换上屏!
        val launchToken = ++pendingLaunchToken
        thirdPartyOnCarDisplay = false
        hasPreLaunchFingerprint = false
        pendingLaunchStartMs = System.currentTimeMillis()
        pendingLaunchPkg = pkg
        CarPlayPresentation.launchPackageOnDisplay(
            context = this,
            pkg = pkg,
            displayId = did,
            adbShellRunner = adbRunner,
            forceColdStart = true
        ) { ok, msg ->
            if (ok) {
                launchedCarPackages.add(pkg)
                lastCarAppPkg = pkg
                lastCarAppLabel = label
                amapAutoColdStartedDisplayId = did
                thirdPartyStackDirty = false
                rapidBackPressCount = 0
                if (isAmapAuto) {
                    AmapAutoBridge.requestStatusSync(this)
                }
                consecutiveBlackFrames = 0
                blackFrameWatchStartMs = System.currentTimeMillis() + 2500L
                // 兜底超时 (2.4s)：若应用首帧接近纯暗色未触发差异门控，2.4 秒后安全放行上屏 (若用户已切主页则按 token 取消)
                mainHandler.postDelayed({
                    if (!stopping && !isKeyguardActuallyLocked() &&
                        pendingLaunchToken == launchToken && pendingLaunchPkg == pkg
                    ) {
                        pendingLaunchPkg = null
                        thirdPartyOnCarDisplay = true
                        client?.resetPrevFrame()
                    }
                }, 2400L)
                notifyState(true, "$label $msg")
            } else {
                if (pendingLaunchToken == launchToken) pendingLaunchPkg = null
                returnToCockpitHome(resetDiff = false)
                notifyState(true, msg)
            }
        }
    }

    /** 对 RGB565 帧采集 8x8=64 网格快速像素指纹，并返回非纯黑采样点数 (用于零闪屏目标应用切换检测) */
    private fun sampleFrameFingerprint(buf: ShortArray, w: Int, h: Int, out64: IntArray): Int {
        var nonBlack = 0
        var idx = 0
        for (gy in 0 until 8) {
            val y = ((gy * 2 + 1) * h) / 16
            val row = y * w
            for (gx in 0 until 8) {
                val x = ((gx * 2 + 1) * w) / 16
                val px = buf[row + x].toInt() and 0xFFFF
                out64[idx++] = px
                if (px > 0x0841) nonBlack++
            }
        }
        return nonBlack
    }

    private fun countFingerprintDiff(a: IntArray, b: IntArray): Int {
        var diff = 0
        for (i in 0 until 64) {
            val p1 = a[i]
            val p2 = b[i]
            val dr = kotlin.math.abs(((p1 ushr 11) and 0x1F) - ((p2 ushr 11) and 0x1F))
            val dg = kotlin.math.abs(((p1 ushr 5) and 0x3F) - ((p2 ushr 5) and 0x3F))
            val db = kotlin.math.abs((p1 and 0x1F) - (p2 and 0x1F))
            if (dr > 3 || dg > 5 || db > 3) diff++
        }
        return diff
    }

    /** 读取单张 SIM 卡的真实信号格数 (0..4) 与网络制式 (0=无,1=4G,2=5G) */
    @SuppressLint("MissingPermission")
    private fun readSubSignal(baseTm: TelephonyManager, subId: Int, hasPhonePerm: Boolean): Pair<Int, Int>? {
        return try {
            val stm = if (subId != SubscriptionManager.INVALID_SUBSCRIPTION_ID) {
                baseTm.createForSubscriptionId(subId)
            } else {
                baseTm
            }
            val ss = stm.signalStrength ?: return null
            val cells = try { ss.cellSignalStrengths } catch (_: Throwable) { emptyList() }
            if (cells.isEmpty() && ss.level <= 0 && !hasPhonePerm) return null
            var bars = ss.level.coerceIn(0, 4)
            var hasNr = false
            var hasLte = false
            for (cs in cells) {
                val lv = cs.level.coerceIn(0, 4)
                if (lv > bars) bars = lv
                if (cs is CellSignalStrengthNr) hasNr = true
                else if (cs is CellSignalStrengthLte) hasLte = true
            }
            var net = when {
                hasNr -> 2
                hasLte -> 1
                else -> 0
            }
            if (hasPhonePerm) {
                val dataNet = try { stm.dataNetworkType } catch (_: Throwable) { TelephonyManager.NETWORK_TYPE_UNKNOWN }
                if (dataNet == TelephonyManager.NETWORK_TYPE_NR) net = 2
                else if (dataNet == TelephonyManager.NETWORK_TYPE_LTE && net == 0) net = 1
            }
            if (net == 0 && bars > 0) net = 1
            bars to net
        } catch (_: Throwable) {
            null
        }
    }

    /**
     * 采集手机实时电量、充电状态、双卡 (SIM1 + SIM2) 信号格数 (0..4) 与主网络制式 (0=无,1=4G,2=5G,3=WiFi)
     * 优先走官方 SubscriptionManager 按物理卡槽顺序读取双卡；未授 READ_PHONE_STATE 时自动零权限探测双卡!
     */
    @SuppressLint("MissingPermission")
    private fun queryPhoneStatus(): IntArray {
        var battPct = -1
        var charging = 0
        var sig1Bars = 0
        var activeNet = 0
        var sig2Bars = -1
        var net2Type = 0

        try {
            val bi = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            if (bi != null) {
                val level = bi.getIntExtra(BatteryManager.EXTRA_LEVEL, -1)
                val scale = bi.getIntExtra(BatteryManager.EXTRA_SCALE, 100).coerceAtLeast(1)
                if (level >= 0) battPct = ((level * 100) / scale).coerceIn(0, 100)
                val status = bi.getIntExtra(BatteryManager.EXTRA_STATUS, -1)
                val plugged = bi.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0)
                if (status == BatteryManager.BATTERY_STATUS_CHARGING || plugged != 0) {
                    charging = 1
                }
            }
        } catch (_: Throwable) {}

        if (battPct < 0) {
            try {
                val bm = getSystemService(BATTERY_SERVICE) as? BatteryManager
                val cap = bm?.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY) ?: -1
                if (cap in 0..100) battPct = cap
                if (charging == 0 && bm?.isCharging == true) charging = 1
            } catch (_: Throwable) {}
        }

        val caps = try {
            val cm = getSystemService(CONNECTIVITY_SERVICE) as? ConnectivityManager
            cm?.activeNetwork?.let { cm.getNetworkCapabilities(it) }
        } catch (_: Throwable) {
            null
        }

        // 1. 优先同步手机真实单卡/双卡蜂窝信号强度与 5G/4G 制式
        try {
            val baseTm = getSystemService(TELEPHONY_SERVICE) as? TelephonyManager
            if (baseTm != null) {
                val hasPhonePerm = checkSelfPermission(Manifest.permission.READ_PHONE_STATE) == PackageManager.PERMISSION_GRANTED
                val dataSubId = SubscriptionManager.getDefaultDataSubscriptionId()
                val simReadings = ArrayList<Triple<Int, Int, Int>>(2) // (subId, bars, net)

                if (hasPhonePerm) {
                    try {
                        val sm = getSystemService(TELEPHONY_SUBSCRIPTION_SERVICE) as? SubscriptionManager
                        val subs = sm?.activeSubscriptionInfoList?.sortedBy { it.simSlotIndex }.orEmpty()
                        for (sub in subs.take(2)) {
                            val res = readSubSignal(baseTm, sub.subscriptionId, true)
                            if (res != null) {
                                simReadings.add(Triple(sub.subscriptionId, res.first, res.second))
                            } else {
                                simReadings.add(Triple(sub.subscriptionId, 0, 0))
                            }
                        }
                    } catch (_: Throwable) {}
                }

                // 若未授 READ_PHONE_STATE 或 ROM 返回空列表，零权限自动探测双卡活跃 subId
                if (simReadings.isEmpty()) {
                    val modemCap = try {
                        if (Build.VERSION.SDK_INT >= 30) baseTm.activeModemCount.coerceIn(1, 2)
                        else @Suppress("DEPRECATION") baseTm.phoneCount.coerceIn(1, 2)
                    } catch (_: Throwable) {
                        2
                    }
                    val candidates = LinkedHashSet<Int>()
                    if (dataSubId != SubscriptionManager.INVALID_SUBSCRIPTION_ID) candidates.add(dataSubId)
                    val voiceSub = SubscriptionManager.getDefaultVoiceSubscriptionId()
                    if (voiceSub != SubscriptionManager.INVALID_SUBSCRIPTION_ID) candidates.add(voiceSub)
                    val smsSub = SubscriptionManager.getDefaultSmsSubscriptionId()
                    if (smsSub != SubscriptionManager.INVALID_SUBSCRIPTION_ID) candidates.add(smsSub)
                    for (id in 1..6) candidates.add(id)

                    val found = ArrayList<Triple<Int, Int, Int>>(2)
                    for (id in candidates.sorted()) {
                        if (found.size >= modemCap) break
                        val res = readSubSignal(baseTm, id, hasPhonePerm)
                        if (res != null) {
                            found.add(Triple(id, res.first, res.second))
                        }
                    }
                    if (found.isEmpty()) {
                        val defRes = readSubSignal(baseTm, SubscriptionManager.INVALID_SUBSCRIPTION_ID, hasPhonePerm)
                        if (defRes != null) found.add(Triple(dataSubId, defRes.first, defRes.second))
                    }
                    simReadings.addAll(found)
                }

                if (simReadings.isNotEmpty()) {
                    sig1Bars = simReadings[0].second
                    var net1 = simReadings[0].third
                    if (simReadings.size >= 2) {
                        sig2Bars = simReadings[1].second
                        net2Type = simReadings[1].third
                    }
                    // 优先取当前数据卡的网络制式显示在电量旁 (如 5G 87% / 4G 87%)
                    val dataReading = simReadings.firstOrNull { it.first == dataSubId } ?: simReadings[0]
                    activeNet = when {
                        dataReading.third > 0 -> dataReading.third
                        net1 > 0 -> net1
                        net2Type > 0 -> net2Type
                        caps?.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) == true -> 1
                        caps?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true -> 3
                        else -> 0
                    }
                }
            }
        } catch (_: Throwable) {}

        // 2. 无 SIM 卡或仅连 Wi-Fi 时自动回退 Wi-Fi 信号强度，避免信号图标常暗
        if (sig1Bars == 0 && sig2Bars < 0 && caps != null) {
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) {
                activeNet = 3
                try {
                    val wm = applicationContext.getSystemService(WIFI_SERVICE) as? WifiManager
                    @Suppress("DEPRECATION")
                    val rssi = wm?.connectionInfo?.rssi ?: -127
                    sig1Bars = when {
                        rssi >= -55 -> 4
                        rssi >= -67 -> 3
                        rssi >= -78 -> 2
                        rssi >= -90 -> 1
                        else -> 0
                    }
                } catch (_: Throwable) {
                    sig1Bars = 3
                }
            } else if (caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)) {
                activeNet = 1
                sig1Bars = 3
            }
        }

        return intArrayOf(battPct, charging, sig1Bars, activeNet, sig2Bars, net2Type)
    }

    private fun sendPhoneStatusHeartbeat(c: ProtocolClient) {
        val st = queryPhoneStatus()
        c.sendHeartbeat(
            battPct = st[0],
            charging = (st[1] != 0),
            sigBars = st[2],
            netType = st[3],
            sig2Bars = st[4],
            net2Type = st[5]
        )
    }

    private fun startHeartbeatLoop(c: ProtocolClient) {
        heartbeatActive = true
        thread(name = "zcar-heartbeat", priority = (Thread.NORM_PRIORITY + 2).coerceAtMost(Thread.MAX_PRIORITY)) {
            // 连接成功瞬间立刻推送首包手机电量与信号，让车机侧边栏 0 延迟点亮
            try {
                if (heartbeatActive && !stopping && c.isConnected) {
                    sendPhoneStatusHeartbeat(c)
                }
            } catch (_: Throwable) {}
            while (heartbeatActive && !stopping && c.isConnected) {
                try {
                    // 每 1.5s 同步手机电量/信号并采集车机遥测 ACK (解码耗时/实时帧率/剩余内存/动态帧率设置)
                    Thread.sleep(1500L)
                    if (!heartbeatActive || stopping || !c.isConnected) break
                    sendPhoneStatusHeartbeat(c)
                } catch (_: Throwable) {
                    break
                }
            }
        }
    }

    private fun notifyState(running: Boolean, msg: String) {
        isRunning = running
        currentStatusText = msg
        try {
            val i = Intent(ACTION_STATE_CHANGED).setPackage(packageName).apply {
                putExtra(EXTRA_RUNNING, running)
                putExtra(EXTRA_STATUS_MSG, msg)
            }
            sendBroadcast(i)
        } catch (_: Throwable) {
        }
    }

    private fun startForegroundSafe(contentText: String, forMediaProjection: Boolean): Boolean {
        return try {
            val nm = getSystemService(NOTIFICATION_SERVICE) as NotificationManager
            val ch = NotificationChannel(CHANNEL_ID, "ZCarlink+ 息屏保活与投屏", NotificationManager.IMPORTANCE_LOW)
            nm.createNotificationChannel(ch)

            val openIntent = Intent(this, MainActivity::class.java)
            val piFlags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
            val openPi = PendingIntent.getActivity(this, 0, openIntent, piFlags)

            val blackIntent = Intent(this, ProjectionService::class.java).apply { action = ACTION_ENTER_BLACK_SCREEN }
            val blackPi = PendingIntent.getService(this, 2, blackIntent, piFlags)

            val stopIntent = Intent(this, ProjectionService::class.java).apply { action = ACTION_STOP_SERVICE }
            val stopPi = PendingIntent.getService(this, 1, stopIntent, piFlags)

            val notif: Notification = Notification.Builder(this, CHANNEL_ID)
                .setContentTitle("ZCarlink+ 车机互联运行中")
                .setContentText(contentText)
                .setSmallIcon(R.drawable.ic_stat_carlink)
                .setCategory(Notification.CATEGORY_NAVIGATION)
                .setOngoing(true)
                .setContentIntent(openPi)
                .addAction(Notification.Action.Builder(null, "黑屏省电", blackPi).build())
                .addAction(Notification.Action.Builder(null, "停止互联", stopPi).build())
                .build()

            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                val hasLocPerm = checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED ||
                    checkSelfPermission(Manifest.permission.ACCESS_COARSE_LOCATION) == PackageManager.PERMISSION_GRANTED
                val fgsType = if (forMediaProjection) {
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION
                } else if (hasLocPerm) {
                    // 同时声明 CONNECTED_DEVICE + LOCATION + DATA_SYNC：MIUI/HyperOS 相机内存调度保护外设互联与导航定位，大幅降低被相机挤掉风险!
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE or
                        ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION or
                        ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC
                } else {
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE or
                        ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC
                }
                try {
                    startForeground(NOTIF_ID, notif, fgsType)
                } catch (_: Throwable) {
                    try {
                        startForeground(
                            NOTIF_ID,
                            notif,
                            if (forMediaProjection) ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION
                            else if (hasLocPerm) ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC or ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION
                            else ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC
                        )
                    } catch (_: Throwable) {
                        startForeground(
                            NOTIF_ID,
                            notif,
                            if (forMediaProjection) ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION
                            else ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC
                        )
                    }
                }
            } else {
                startForeground(NOTIF_ID, notif)
            }
            true
        } catch (_: Throwable) {
            false
        }
    }

    private fun startCapture(width: Int, height: Int, maxFps: Int, handler: Handler) {
        if (stopping) return
        var lastFrameNs = 0L
        val curFpScratch = IntArray(64)

        val reader = try {
            ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 3)
        } catch (t: Throwable) {
            notifyState(false, "初始化图像采集失败: ${t.message}")
            stopSelf()
            return
        }
        imageReader = reader
        val rgb565Buf = ShortArray(width * height)
        var rawRgba = ByteArray(0)
        var rgbaInts = IntArray(0)

        // 全色深 16-bit RGB565 (彻底移除旧版 RGB454 量化带来的色带与边缘模糊)
        val rMask = 0xF8
        val gMask = 0xFC
        val bMask = 0xF8
        var lastSharpenCheckMs = 0L

        // 静止 220ms 可中断分片无损锐化 + 离屏保活定时器 (一碰屏幕立即让路，丝滑与锐度兼得!)
        val sharpenTicker = object : Runnable {
            override fun run() {
                if (stopping) return
                val now = System.currentTimeMillis()
                val c = client
                if (c != null && c.isConnected && c.lastFrameWasMjpeg &&
                    !cameraInUse && now >= cameraCooldownUntilMs &&
                    (now - c.lastVideoFrameTxMs) >= 120L &&
                    (now - lastUserInputMs) >= 180L &&
                    (now - lastSharpenCheckMs) >= 150L &&
                    isEncodingFrame.compareAndSet(false, true)
                ) {
                    lastSharpenCheckMs = now
                    try {
                        val activeBuf = if (independentMode && !thirdPartyOnCarDisplay && cockpitRgb565.size == width * height) {
                            cockpitRgb565
                        } else {
                            rgb565Buf
                        }
                        c.sendLosslessSharpenPass(activeBuf, width, height) {
                            stopping || (System.currentTimeMillis() - lastUserInputMs) < 200L
                        }
                    } finally {
                        isEncodingFrame.set(false)
                    }
                }
                if (independentMode && !thirdPartyOnCarDisplay) {
                    scheduleCockpitFrame(force = false)
                }
                handler.postDelayed(this, 240L)
            }
        }
        handler.postDelayed(sharpenTicker, 260L)

        reader.setOnImageAvailableListener({ r ->
            if (stopping) return@setOnImageAvailableListener
            val img = try { r.acquireLatestImage() } catch (_: Throwable) { null }
                ?: return@setOnImageAvailableListener

            try {
                // 独立车机主页/全屏地图/音乐/应用页全部由离屏 Canvas 无损直绘 (仅在运行第三方应用或等待新应用首帧门控时读取 ImageReader)
                val awaitingLaunch = (pendingLaunchPkg != null)
                if (independentMode && !thirdPartyOnCarDisplay && !awaitingLaunch) return@setOnImageAvailableListener
                val nowNs = System.nanoTime()
                // 闭环动态帧率节拍: 实时同步车机设置页改动的帧率 + 车机真实解码耗时，绝不积压掉帧!
                val cLive = client
                val liveFps = (cLive?.targetFps ?: maxFps).coerceIn(15, 60)
                val liveMinNs = 1_000_000_000L / liveFps
                val writeMs = cLive?.lastFrameWriteMs ?: 0L
                val decMs = if (cLive?.supportsTelemetry == true) cLive.headUnitDecodeMs.toLong() else 0L
                val paceMs = maxOf(writeMs + 2L, if (decMs > 24L) decMs else 0L)
                val baseInterval = if (awaitingLaunch) 40_000_000L else maxOf(liveMinNs, paceMs * 1_000_000L)
                val nowMs = System.currentTimeMillis()
                val effectiveInterval = when {
                    cameraInUse && !awaitingLaunch -> maxOf(baseInterval, 350_000_000L)
                    nowMs < cameraCooldownUntilMs && !awaitingLaunch -> maxOf(baseInterval, 180_000_000L)
                    else -> baseInterval
                }
                if (nowNs - lastFrameNs < effectiveInterval) return@setOnImageAvailableListener
                if (!isEncodingFrame.compareAndSet(false, true)) return@setOnImageAvailableListener
                lastFrameNs = nowNs

                try {
                    val planes = img.planes
                    if (planes.isEmpty()) return@setOnImageAvailableListener
                    val plane = planes[0]
                    val buf = plane.buffer
                    val pixelStride = plane.pixelStride.coerceAtLeast(4)
                    val rowStride = plane.rowStride
                    val availBytes = buf.remaining()
                    if (availBytes <= 0 || rowStride <= 0) return@setOnImageAvailableListener

                    val neededBytes = rowStride * (height - 1) + width * pixelStride
                    val copyBytes = minOf(neededBytes, availBytes)

                    if (pixelStride == 4 && (rowStride and 3) == 0 && copyBytes >= 4) {
                        // 32-bit 整字批量拷贝转换 RGBA->RGB565，较逐字节索引提速 3 倍!
                        val intCount = copyBytes ushr 2
                        if (rgbaInts.size < intCount) {
                            rgbaInts = IntArray(intCount)
                        }
                        buf.position(0)
                        buf.order(java.nio.ByteOrder.LITTLE_ENDIAN)
                        buf.asIntBuffer().get(rgbaInts, 0, intCount)
                        val intRowStride = rowStride ushr 2
                        var dstIdx = 0
                        for (y in 0 until height) {
                            val rowBase = y * intRowStride
                            if (rowBase >= intCount) break
                            val copyW = minOf(width, intCount - rowBase)
                            var x = 0
                            while (x < copyW) {
                                val rgba = rgbaInts[rowBase + x]
                                val rr = (rgba and 0xF8) shl 8
                                val gg = (rgba ushr 5) and 0x07E0
                                val bb = (rgba ushr 19) and 0x001F
                                rgb565Buf[dstIdx++] = (rr or gg or bb).toShort()
                                x++
                            }
                            while (x < width && dstIdx < rgb565Buf.size) {
                                rgb565Buf[dstIdx++] = 0
                                x++
                            }
                        }
                    } else {
                        if (rawRgba.size < copyBytes) {
                            rawRgba = ByteArray(copyBytes)
                        }
                        buf.position(0)
                        buf.get(rawRgba, 0, copyBytes)

                        var dstIdx = 0
                        val maxSafeIdx = copyBytes - 3
                        for (y in 0 until height) {
                            val p = y * rowStride
                            if (p > maxSafeIdx) break
                            for (x in 0 until width) {
                                val idx = p + x * pixelStride
                                if (idx <= maxSafeIdx) {
                                    val r8 = rawRgba[idx].toInt() and rMask
                                    val g8 = rawRgba[idx + 1].toInt() and gMask
                                    val b8 = rawRgba[idx + 2].toInt() and bMask
                                    rgb565Buf[dstIdx++] = ((r8 shl 8) or (g8 shl 3) or (b8 ushr 3)).toShort()
                                } else if (dstIdx < rgb565Buf.size) {
                                    rgb565Buf[dstIdx++] = 0
                                }
                            }
                        }
                    }

                    // 零闪屏新应用首帧门控:
                    //   0~480ms: 静默学习副屏底层露出的旧应用 (如 Spotify) 指纹且绝不上屏；
                    //   >=480ms: 仅当画面相对旧应用发生 >=18% 剧烈变化且非纯黑 (目标新应用首帧已真正绘制)，才立刻放行上屏，彻底杜绝闪现第二个应用!
                    if (independentMode && pendingLaunchPkg != null) {
                        val elapsed = System.currentTimeMillis() - pendingLaunchStartMs
                        val nonBlack = sampleFrameFingerprint(rgb565Buf, width, height, curFpScratch)
                        if (elapsed < 480L) {
                            System.arraycopy(curFpScratch, 0, preLaunchFingerprint, 0, 64)
                            hasPreLaunchFingerprint = true
                            return@setOnImageAvailableListener
                        }
                        val isNewWindow = nonBlack >= 6 &&
                            (!hasPreLaunchFingerprint || countFingerprintDiff(curFpScratch, preLaunchFingerprint) >= 12)
                        if (!isNewWindow) {
                            return@setOnImageAvailableListener
                        }
                        pendingLaunchPkg = null
                        thirdPartyOnCarDisplay = true
                        blackFrameWatchStartMs = 0L
                        consecutiveBlackFrames = 0
                        client?.resetPrevFrame()
                    }

                    // 锁屏时钟遮挡自愈检测: 仅当系统真正锁屏且副屏被 19:56 🔒 单色覆盖层挡住时，丢弃该锁屏帧并无感转入全屏实时地图 (不退主页!)
                    if (independentMode && thirdPartyOnCarDisplay && isKeyguardActuallyLocked() &&
                        isKeyguardOverlayFrame(rgb565Buf, width, height)
                    ) {
                        mainHandler.post { handleKeyguardCoveredThirdParty() }
                        return@setOnImageAvailableListener
                    }

                    // 黑屏自愈检测：若投放第三方应用后连续出现纯黑帧 (>98% 全黑)，自动恢复分屏主页绝不卡死黑屏
                    if (thirdPartyOnCarDisplay && blackFrameWatchStartMs > 0L) {
                        val nowMs = System.currentTimeMillis()
                        if (nowMs >= blackFrameWatchStartMs) {
                            var nonBlack = 0
                            var sampleCnt = 0
                            var si = 0
                            val totalPx = rgb565Buf.size
                            while (si < totalPx) {
                                sampleCnt++
                                if ((rgb565Buf[si].toInt() and 0xFFFF) > 0x0841) nonBlack++
                                si += 67
                            }
                            if (sampleCnt > 0 && nonBlack * 50 < sampleCnt) {
                                consecutiveBlackFrames++
                                if (consecutiveBlackFrames >= 4) {
                                    val retryPkg = lastCarAppPkg
                                    val retryLbl = lastCarAppLabel
                                    if (!instantResumeFallbackUsed && retryPkg != null) {
                                        instantResumeFallbackUsed = true
                                        thirdPartyOnCarDisplay = false
                                        amapAutoColdStartedDisplayId = -1
                                        mainHandler.post {
                                            launchAppOnIndependentDisplay(retryPkg, retryLbl, forceFreshLaunch = true)
                                        }
                                    } else {
                                        lastCarAppPkg = null
                                        amapAutoColdStartedDisplayId = -1
                                        returnToCockpitHome(resetDiff = true)
                                    }
                                }
                            } else {
                                // 检测到有效画面，关闭黑屏守卫
                                blackFrameWatchStartMs = 0L
                                consecutiveBlackFrames = 0
                                instantResumeFallbackUsed = false
                            }
                        }
                    }

                    // 缓存最新有效第三方帧，供秒切回导航或 USB 抖动重连后 0ms 瞬显
                    if (thirdPartyOnCarDisplay && blackFrameWatchStartMs == 0L) {
                        lastValidThirdPartyFrameMs = System.currentTimeMillis()
                        if (lastThirdPartyRgb565.size != rgb565Buf.size) {
                            lastThirdPartyRgb565 = ShortArray(rgb565Buf.size)
                        }
                        System.arraycopy(rgb565Buf, 0, lastThirdPartyRgb565, 0, rgb565Buf.size)
                        hasValidThirdPartyFrame = true
                    }

                    val c = client
                    if (c != null && c.isConnected && !stopping) {
                        // 动态第三方应用 (高德导航拖动/行驶等): 局部走无损 Tile-RLE，大面积动态走 Q82 丝滑帧 + 220ms 自动无损锐化
                        c.sendFrameRgb565Delta(rgb565Buf, width, height, preferLossless = false)
                    }
                } finally {
                    isEncodingFrame.set(false)
                }
            } catch (_: Throwable) {
            } finally {
                try { img.close() } catch (_: Throwable) {}
            }
        }, handler)

        try {
            if (independentMode) {
                val dm = getSystemService(DISPLAY_SERVICE) as DisplayManager
                // 根据车机真实物理高度自适应最佳 DPI (800x480/1024x600 严格 160dpi=1.00x 整数像素零发虚!)
                val autoDpi = when {
                    height <= 320 -> 120
                    height <= 600 -> 160
                    else -> 200
                }
                val baseFlags = DisplayManager.VIRTUAL_DISPLAY_FLAG_PUBLIC or
                    DisplayManager.VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY
                // 优先附带 VIRTUAL_DISPLAY_FLAG_DESTROY_CONTENT_ON_REMOVAL (0x100)，销毁副屏时直接销毁其上任务不回弹手机主屏
                val vd = try {
                    dm.createVirtualDisplay(
                        "ZCarlinkCar", width, height, autoDpi,
                        reader.surface, baseFlags or 0x100, null, handler
                    )
                } catch (_: Throwable) {
                    dm.createVirtualDisplay(
                        "ZCarlinkCar", width, height, autoDpi,
                        reader.surface, baseFlags, null, handler
                    )
                }
                virtualDisplay = vd
                carDisplayId = vd.display.displayId
                AmapAutoBridge.start(
                    context = this,
                    onChanged = { carPresentation?.refreshCruiseUi() },
                    onExited = {
                        // 高德车机版主动退出 (如按返回键退出) 时立即回 ZCarlink+ 主页并清理缓存标记，绝不露出底层旧应用!
                        if (!stopping && independentMode && thirdPartyOnCarDisplay &&
                            lastCarAppPkg == AmapAutoBridge.PKG_AMAP_AUTO &&
                            (System.currentTimeMillis() - lastBackInThirdPartyMs) <= 4500L
                        ) {
                            thirdPartyStackDirty = true
                            hasValidThirdPartyFrame = false
                            lastCarAppPkg = null
                            amapAutoColdStartedDisplayId = -1
                            mainHandler.post { returnToCockpitHome(resetDiff = true) }
                        }
                    }
                )
                val pres = CarPlayPresentation(
                    outerContext = this,
                    widthPx = width,
                    heightPx = height,
                    onLaunchAppOnCarDisplay = { pkg, label -> launchAppOnIndependentDisplay(pkg, label) },
                    onStatusBanner = { msg -> notifyState(true, msg) },
                    onFrameDirty = { scheduleCockpitFrame(force = false) }
                )
                carPresentation = pres
                pres.start()
                scheduleCockpitFrame(force = true)
            } else {
                virtualDisplay = projection?.createVirtualDisplay(
                    "ZCarlink", width, height, 160,
                    DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
                    reader.surface, null, handler
                )
            }
        } catch (t: Throwable) {
            notifyState(false, "创建虚拟投屏失败: ${t.message}")
            stopSelf()
        }
    }

    /** 通过仍在存活的 USB ADB 隧道终止投放在虚拟副屏的应用，彻底杜绝释放 VirtualDisplay 时高德车机回弹到手机主屏 */
    private fun cleanupCarDisplayAppsOverAdb(c: ProtocolClient?): Boolean {
        val pkgs = launchedCarPackages.toList()
        if (pkgs.isEmpty()) return true
        var sentViaAdb = false
        if (c != null && c.isConnected && c.supportsAdbShell) {
            val cmd = pkgs.joinToString("; ") { "am force-stop $it" }
            val done = java.util.concurrent.CountDownLatch(1)
            thread(name = "zcar-cleanup-adb") {
                try {
                    sentViaAdb = c.sendAdbShell(cmd)
                } catch (_: Throwable) {
                } finally {
                    done.countDown()
                }
            }
            try { done.await(220L, java.util.concurrent.TimeUnit.MILLISECONDS) } catch (_: Throwable) {}
            if (sentViaAdb) {
                try { Thread.sleep(160L) } catch (_: Throwable) {}
                launchedCarPackages.clear()
            }
        }
        return sentViaAdb
    }

    private fun releaseActiveSession() {
        stopping = true
        heartbeatActive = false
        thirdPartyOnCarDisplay = false
        BlackScreenActivity.closeIfOpen(this)

        val hadCarApps = launchedCarPackages.isNotEmpty()
        val pkgsSnapshot = launchedCarPackages.toList()
        val cleanedByAdb = cleanupCarDisplayAppsOverAdb(client)
        if (!cleanedByAdb && pkgsSnapshot.isNotEmpty()) {
            try {
                val am = getSystemService(ACTIVITY_SERVICE) as? ActivityManager
                for (p in pkgsSnapshot) {
                    try { am?.killBackgroundProcesses(p) } catch (_: Throwable) {}
                }
            } catch (_: Throwable) {}
        }
        launchedCarPackages.clear()

        carDisplayId = Display.DEFAULT_DISPLAY
        amapAutoColdStartedDisplayId = -1
        lastCarAppPkg = null
        lastCarAppLabel = ""
        thirdPartyStackDirty = false
        lastBackInThirdPartyMs = 0L
        rapidBackPressCount = 0
        pendingLaunchPkg = null
        pendingLaunchToken++
        hasPreLaunchFingerprint = false
        instantResumeFallbackUsed = false
        hasValidThirdPartyFrame = false
        mapPausedByKeyguard = false
        lastValidThirdPartyFrameMs = 0L
        captureHandlerRef = null
        AmapAutoBridge.stop(this)
        val pres = carPresentation
        carPresentation = null
        pres?.stop()
        val hadVd = (virtualDisplay != null)
        try { virtualDisplay?.release() } catch (_: Throwable) {}
        virtualDisplay = null
        try { imageReader?.setOnImageAvailableListener(null, null) } catch (_: Throwable) {}
        try { imageReader?.close() } catch (_: Throwable) {}
        imageReader = null
        try { client?.disconnect() } catch (_: Throwable) {}
        client = null
        try { aoaConn?.close() } catch (_: Throwable) {}
        aoaConn = null
        try { projection?.stop() } catch (_: Throwable) {}
        projection = null
        try { captureThread?.quitSafely() } catch (_: Throwable) {}
        captureThread = null

        // 若是先拔线再点停止 (ADB 通道已断无法 force-stop)，释放副屏后把 ZCarlink+ 或桌面拉回前台，严防高德车机弹出霸占手机屏幕!
        if (hadVd && hadCarApps && !cleanedByAdb) {
            mainHandler.postDelayed({
                try {
                    if (MainActivity.isForegroundInstance) {
                        val back = Intent(this, MainActivity::class.java).apply {
                            addFlags(
                                Intent.FLAG_ACTIVITY_NEW_TASK or
                                    Intent.FLAG_ACTIVITY_SINGLE_TOP or
                                    Intent.FLAG_ACTIVITY_REORDER_TO_FRONT
                            )
                        }
                        startActivity(back)
                    } else if (!isKeyguardActuallyLocked()) {
                        val home = Intent(Intent.ACTION_MAIN).apply {
                            addCategory(Intent.CATEGORY_HOME)
                            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        }
                        startActivity(home)
                    }
                } catch (_: Throwable) {}
            }, 180L)
        }
    }

    override fun onDestroy() {
        try {
            val cm = getSystemService(CAMERA_SERVICE) as? CameraManager
            cm?.unregisterAvailabilityCallback(cameraAvailabilityCb)
        } catch (_: Throwable) {}
        try { unregisterReceiver(serviceReceiver) } catch (_: Throwable) {}
        releaseActiveSession()
        releaseKeepAliveLocks()
        notifyState(false, "已停止投屏")
        super.onDestroy()
    }
}
