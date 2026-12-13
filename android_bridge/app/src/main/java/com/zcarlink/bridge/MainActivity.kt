package com.zcarlink.bridge

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
import android.content.BroadcastReceiver
import android.content.ComponentCallbacks2
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ActivityInfo
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.BatteryManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.provider.Settings
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.BaseAdapter
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.GridView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.concurrent.thread

/**
 * ZCarlink+ v1.5 车载驾驶舱主界面 (稳定性与防卡退深度加固版):
 *   - 全面消除主线程 IO / 全量图标解码 (彻底根除 ANR 卡顿与 OOM 闪退)
 *   - 应用中心采用原生 GridView + BaseAdapter 视图复用 + 96x96 LruCache 异步图标加载
 *   - 所有弹窗严格检查 Activity 生命周期 (根除 BadTokenException 闪退)
 *   - 防粘性广播重复弹窗、安全前景服务启动、横竖屏自适应 Dock 栏
 */
class MainActivity : Activity() {

    companion object {
        private const val REQ_MEDIA_PROJ = 1001
        private const val REQ_NOTIF_PERM = 1002
        private const val ACTION_USB_STATE = "android.hardware.usb.action.USB_STATE"

        private const val TAB_HOME = 0
        private const val TAB_CONNECT = 1
        private const val TAB_APPS = 2
        private const val TAB_SETTINGS = 3

        @Volatile var isForegroundInstance: Boolean = false
            private set
    }

    private lateinit var settings: AppSettings
    private lateinit var palette: CarUiHelper.Palette
    private var currentTab = TAB_CONNECT

    private lateinit var contentContainer: FrameLayout
    private var dockClockView: TextView? = null
    private var dockStatusDot: View? = null
    private val dockButtons = mutableListOf<LinearLayout>()

    // 当前 Tab 的活动视图引用 (切 Tab 时清空避免泄漏旧 View 树)
    private var homeTimeView: TextView? = null
    private var homeDateView: TextView? = null
    private var homeStatusBadge: TextView? = null
    private var homeMainBtn: TextView? = null
    private var homeUsbSummary: TextView? = null
    private var connectUsbStatus: TextView? = null
    private var connectBlackScreenBtn: TextView? = null
    private var connectStopBtn: TextView? = null
    private var connectHostInput: EditText? = null
    private var connectPortInput: EditText? = null
    private var connectLogView: TextView? = null

    private val logLines = ArrayList<String>()
    private var pendingMode: String = ProjectionService.MODE_TCP
    private var activeDialog: Dialog? = null
    private var lastUsbPlugged = false
    private var usbStickySkipped = false
    @Volatile private var isActivityResumed = false

    private val uiHandler = Handler(Looper.getMainLooper())
    private val clockTicker = object : Runnable {
        override fun run() {
            if (!isFinishing && !isDestroyed) {
                updateClockViews()
                uiHandler.postDelayed(this, 1000L)
            }
        }
    }

    private val systemReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (isFinishing || isDestroyed) return
            when (intent?.action) {
                ProjectionService.ACTION_STATE_CHANGED -> {
                    val running = intent.getBooleanExtra(ProjectionService.EXTRA_RUNNING, false)
                    val msg = intent.getStringExtra(ProjectionService.EXTRA_STATUS_MSG) ?: ""
                    appendLog("[状态] $msg")
                    updateLiveStatusViews(running, msg)
                }
                UsbManager.ACTION_USB_ACCESSORY_ATTACHED -> {
                    appendLog("[USB] 检测到车机 AOA 配件接入")
                    if (settings.autoUsbConnect && !ProjectionService.isRunning) {
                        inspectUsbState(showDialog = false)
                    } else {
                        refreshUsbTextsAsync()
                    }
                }
                UsbManager.ACTION_USB_ACCESSORY_DETACHED -> {
                    appendLog("[USB] AOA 配件已断开")
                    dismissDialog()
                    refreshUsbTextsAsync()
                }
                UsbTransportManager.ACTION_USB_PERMISSION -> {
                    val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
                    if (granted) {
                        appendLog("[USB] AOA 权限已授予")
                        showAoaConnectDialog()
                    } else {
                        appendLog("[USB] 用户拒绝了 AOA 权限")
                    }
                }
                ACTION_USB_STATE -> {
                    val connected = intent.getBooleanExtra("connected", false)
                    val rndis = intent.getBooleanExtra("rndis", false) ||
                        intent.getBooleanExtra("ncm", false)
                    // 跳过 registerReceiver 瞬间触发的首次历史粘性广播，避免刚打开 App 就乱弹窗
                    if (!usbStickySkipped) {
                        usbStickySkipped = true
                        lastUsbPlugged = connected
                        refreshUsbTextsAsync()
                        return
                    }
                    if (connected && (!lastUsbPlugged || rndis)) {
                        lastUsbPlugged = true
                        appendLog("[USB] 数据线已连接 (USB共享=$rndis)")
                        if (settings.autoUsbConnect && !ProjectionService.isRunning) {
                            appendLog("[USB] 已开启插入自动连接，正在启动独立车机互联...")
                            startIndependentCarSession(ProjectionService.MODE_USB_ADB)
                        } else {
                            refreshUsbTextsAsync()
                        }
                    } else if (!connected && lastUsbPlugged) {
                        lastUsbPlugged = false
                        appendLog("[USB] 数据线已拔出")
                        dismissDialog()
                        refreshUsbTextsAsync()
                    }
                }
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        settings = AppSettings(this)
        applyScreenFlags()
        appendLog("ZCarlink+ v2.14.0 就绪 · 抗相机查杀低内存自愈 · 切应用零闪屏门控")

        buildRootLayout()
        registerAllReceivers()
        requestNotificationPermissionIfNeeded()
        handleLaunchIntent(intent)

        if (settings.autoDiscoverOnStart) {
            triggerWifiDiscover(silent = true)
        }
        // 后台预热本机应用列表，切到【应用】页时零等待秒开
        CarAppCatalog.queryLaunchableAppsAsync(this) {}
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        dismissDialog()
        buildRootLayout()
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        if (intent != null) {
            setIntent(intent)
            handleLaunchIntent(intent)
        }
    }

    override fun onResume() {
        super.onResume()
        isActivityResumed = true
        isForegroundInstance = true
        uiHandler.removeCallbacks(clockTicker)
        uiHandler.post(clockTicker)
        refreshUsbTextsAsync()
        updateLiveStatusViews(ProjectionService.isRunning, ProjectionService.currentStatusText)
    }

    override fun onPause() {
        isActivityResumed = false
        isForegroundInstance = false
        uiHandler.removeCallbacks(clockTicker)
        super.onPause()
    }

    override fun onDestroy() {
        isActivityResumed = false
        uiHandler.removeCallbacksAndMessages(null)
        dismissDialog()
        try { unregisterReceiver(systemReceiver) } catch (_: Throwable) {}
        super.onDestroy()
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_MODERATE) {
            try { CarAppCatalog.invalidateCache() } catch (_: Throwable) {}
        }
    }

    private fun requestNotificationPermissionIfNeeded() {
        val reqList = ArrayList<String>()
        if (Build.VERSION.SDK_INT >= 33) {
            try {
                if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                    reqList.add(Manifest.permission.POST_NOTIFICATIONS)
                }
            } catch (_: Throwable) {}
        }
        try {
            if (checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) != PackageManager.PERMISSION_GRANTED) {
                reqList.add(Manifest.permission.ACCESS_FINE_LOCATION)
            }
        } catch (_: Throwable) {}
        try {
            if (checkSelfPermission(Manifest.permission.READ_PHONE_STATE) != PackageManager.PERMISSION_GRANTED) {
                reqList.add(Manifest.permission.READ_PHONE_STATE)
            }
        } catch (_: Throwable) {}
        if (reqList.isNotEmpty()) {
            try {
                requestPermissions(reqList.toTypedArray(), REQ_NOTIF_PERM)
            } catch (_: Throwable) {}
        }
    }

    private fun applyScreenFlags() {
        try {
            if (settings.keepScreenOn) {
                window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            } else {
                window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            }
        } catch (_: Throwable) {
        }
    }

    private fun registerAllReceivers() {
        val filter = IntentFilter().apply {
            addAction(ProjectionService.ACTION_STATE_CHANGED)
            addAction(UsbManager.ACTION_USB_ACCESSORY_ATTACHED)
            addAction(UsbManager.ACTION_USB_ACCESSORY_DETACHED)
            addAction(UsbTransportManager.ACTION_USB_PERMISSION)
            addAction(ACTION_USB_STATE)
        }
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(systemReceiver, filter, RECEIVER_EXPORTED)
            } else {
                registerReceiver(systemReceiver, filter)
            }
        } catch (_: Throwable) {
        }
    }

    private fun clearTabViewRefs() {
        homeTimeView = null
        homeDateView = null
        homeStatusBadge = null
        homeMainBtn = null
        homeUsbSummary = null
        connectUsbStatus = null
        connectBlackScreenBtn = null
        connectStopBtn = null
        connectHostInput = null
        connectPortInput = null
        connectLogView = null
    }

    /** 构建 CarLife+ 风格主框架（横屏左右 Dock，竖屏底部 Dock） */
    private fun buildRootLayout() {
        palette = CarUiHelper.palette(settings.themeMode == AppSettings.THEME_DARK)
        window.statusBarColor = palette.bgDock
        window.navigationBarColor = palette.bgDock

        val isLandscape = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        val root = LinearLayout(this).apply {
            orientation = if (isLandscape) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
            setBackgroundColor(palette.bgMain)
        }

        contentContainer = FrameLayout(this).apply {
            layoutParams = if (isLandscape) {
                LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f)
            } else {
                LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f)
            }
        }

        val dock = buildDockBar(isLandscape)

        if (isLandscape) {
            if (settings.dockSide == AppSettings.DOCK_LEFT) {
                root.addView(dock)
                root.addView(contentContainer)
            } else {
                root.addView(contentContainer)
                root.addView(dock)
            }
        } else {
            root.addView(buildPortraitTopBar())
            root.addView(contentContainer)
            root.addView(dock)
        }

        setContentView(root)
        switchTab(currentTab)
        updateClockViews()
    }

    private fun buildPortraitTopBar(): View {
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(palette.bgDock)
            setPadding(CarUiHelper.dp(this@MainActivity, 16), CarUiHelper.dp(this@MainActivity, 12),
                CarUiHelper.dp(this@MainActivity, 16), CarUiHelper.dp(this@MainActivity, 12))
        }
        // 参考小米 CarLink 极简白底多彩流体互联圆角徽标
        val logoBox = ImageView(this).apply {
            setImageResource(R.drawable.ic_launcher_foreground)
            scaleType = ImageView.ScaleType.CENTER_CROP
            background = CarUiHelper.roundRect(this@MainActivity, Color.WHITE, 10)
            val sz = CarUiHelper.dp(this@MainActivity, 32)
            layoutParams = LinearLayout.LayoutParams(sz, sz).apply {
                marginEnd = CarUiHelper.dp(this@MainActivity, 10)
            }
        }
        val dot = View(this).apply {
            val sz = CarUiHelper.dp(this@MainActivity, 8)
            layoutParams = LinearLayout.LayoutParams(sz, sz).apply {
                marginEnd = CarUiHelper.dp(this@MainActivity, 8)
            }
            background = CarUiHelper.roundRect(
                this@MainActivity,
                if (ProjectionService.isRunning) palette.accentGreen else palette.accentAmber,
                4
            )
        }
        dockStatusDot = dot

        val brand = TextView(this).apply {
            text = "ZCarlink+"
            textSize = 18f
            setTypeface(null, Typeface.BOLD)
            setTextColor(palette.textPrimary)
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }

        val btnOrient = CarUiHelper.makePillButton(
            this, "横屏", palette.bgCardAlt, palette.textPrimary, 10
        ) { toggleOrientation() }

        bar.addView(logoBox)
        bar.addView(dot)
        bar.addView(brand)
        bar.addView(btnOrient)
        return bar
    }

    private fun buildDockBar(isLandscape: Boolean): View {
        dockButtons.clear()
        val dock = LinearLayout(this).apply {
            orientation = if (isLandscape) LinearLayout.VERTICAL else LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setBackgroundColor(palette.bgDock)
            layoutParams = if (isLandscape) {
                LinearLayout.LayoutParams(CarUiHelper.dp(this@MainActivity, 82), LinearLayout.LayoutParams.MATCH_PARENT)
            } else {
                LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, CarUiHelper.dp(this@MainActivity, 64))
            }
            val p = CarUiHelper.dp(this@MainActivity, 6)
            setPadding(p, p, p, p)
        }

        if (isLandscape) {
            val clock = TextView(this).apply {
                text = "12:00"
                textSize = 17f
                setTypeface(null, Typeface.BOLD)
                setTextColor(palette.textPrimary)
                gravity = Gravity.CENTER
                setPadding(0, CarUiHelper.dp(this@MainActivity, 8), 0, CarUiHelper.dp(this@MainActivity, 4))
            }
            dockClockView = clock

            val dot = View(this).apply {
                val sz = CarUiHelper.dp(this@MainActivity, 8)
                layoutParams = LinearLayout.LayoutParams(sz, sz).apply {
                    bottomMargin = CarUiHelper.dp(this@MainActivity, 12)
                }
                background = CarUiHelper.roundRect(
                    this@MainActivity,
                    if (ProjectionService.isRunning) palette.accentGreen else palette.accentAmber,
                    4
                )
            }
            dockStatusDot = dot
            dock.addView(clock)
            dock.addView(dot)
        }

        val items = listOf(
            Triple(TAB_HOME, "⌂", "首页"),
            Triple(TAB_CONNECT, "⇄", "连接"),
            Triple(TAB_APPS, "⊞", "应用"),
            Triple(TAB_SETTINGS, "⚙", "设置")
        )

        for ((tabId, iconChar, label) in items) {
            val btn = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams = if (isLandscape) {
                    LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f).apply {
                        topMargin = CarUiHelper.dp(this@MainActivity, 4)
                        bottomMargin = CarUiHelper.dp(this@MainActivity, 4)
                    }
                } else {
                    LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                        marginStart = CarUiHelper.dp(this@MainActivity, 4)
                        marginEnd = CarUiHelper.dp(this@MainActivity, 4)
                    }
                }
                setOnClickListener { switchTab(tabId) }
            }
            val tvIcon = TextView(this).apply {
                text = iconChar
                textSize = 20f
                gravity = Gravity.CENTER
                setTextColor(palette.textPrimary)
            }
            val tvLbl = TextView(this).apply {
                text = label
                textSize = 11f
                gravity = Gravity.CENTER
                setTextColor(palette.textSecondary)
            }
            btn.addView(tvIcon)
            btn.addView(tvLbl)
            dockButtons.add(btn)
            dock.addView(btn)
        }

        return dock
    }

    private fun switchTab(tabId: Int) {
        currentTab = tabId
        clearTabViewRefs()
        dockButtons.forEachIndexed { idx, btn ->
            val selected = idx == tabId
            btn.background = if (selected) {
                CarUiHelper.roundRect(this, palette.accentBlue, 14)
            } else {
                CarUiHelper.roundRect(this, Color.TRANSPARENT, 14)
            }
            val iconTv = btn.getChildAt(0) as? TextView
            val lblTv = btn.getChildAt(1) as? TextView
            iconTv?.setTextColor(if (selected) Color.WHITE else palette.textSecondary)
            lblTv?.setTextColor(if (selected) Color.WHITE else palette.textSecondary)
        }

        contentContainer.removeAllViews()
        val page: View = when (tabId) {
            TAB_HOME -> buildHomePage()
            TAB_CONNECT -> buildConnectPage()
            TAB_APPS -> buildAppsPage()
            else -> buildSettingsPage()
        }
        contentContainer.addView(page)
        refreshUsbTextsAsync()
        updateLiveStatusViews(ProjectionService.isRunning, ProjectionService.currentStatusText)
    }

    // =========================================================================
    // TAB 0: 首页驾驶舱
    // =========================================================================
    private fun buildHomePage(): View {
        val scroll = ScrollView(this)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = CarUiHelper.dp(this@MainActivity, 16)
            setPadding(pad, pad, pad, pad)
        }

        val hero = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = CarUiHelper.dp(this@MainActivity, 20)
            setPadding(pad, pad, pad, pad)
            background = CarUiHelper.gradientCard(
                this@MainActivity,
                Color.parseColor("#1D4ED8"),
                Color.parseColor("#0F172A"),
                20
            )
        }

        val topRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val timeCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }
        val tvTime = TextView(this).apply {
            text = "12:00"
            textSize = 36f
            setTypeface(null, Typeface.BOLD)
            setTextColor(Color.WHITE)
        }
        homeTimeView = tvTime
        val tvDate = TextView(this).apply {
            text = "ZCarlink+ 车机互联"
            textSize = 13f
            setTextColor(Color.parseColor("#CBD5E1"))
        }
        homeDateView = tvDate
        timeCol.addView(tvTime)
        timeCol.addView(tvDate)

        val statusBadge = TextView(this).apply {
            text = if (ProjectionService.isRunning) "● 投屏运行中" else "● 待连接车机"
            textSize = 12f
            setTextColor(Color.WHITE)
            setPadding(CarUiHelper.dp(this@MainActivity, 12), CarUiHelper.dp(this@MainActivity, 6),
                CarUiHelper.dp(this@MainActivity, 12), CarUiHelper.dp(this@MainActivity, 6))
            background = CarUiHelper.roundRect(
                this@MainActivity,
                if (ProjectionService.isRunning) palette.accentGreen else Color.parseColor("#334155"),
                20
            )
        }
        homeStatusBadge = statusBadge
        topRow.addView(timeCol)
        topRow.addView(statusBadge)
        hero.addView(topRow)

        hero.addView(CarUiHelper.spacer(this, 10))
        val tvUsbLine = TextView(this).apply {
            text = "通道就绪 · Wi-Fi 目标 ${settings.lastHost}:${settings.lastPort}"
            textSize = 13f
            setTextColor(Color.parseColor("#BAE6FD"))
        }
        homeUsbSummary = tvUsbLine
        hero.addView(tvUsbLine)

        hero.addView(CarUiHelper.spacer(this, 16))
        val actionRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val btnMainCast = CarUiHelper.makePillButton(
            this,
            if (ProjectionService.isRunning) "停止车机投屏" else "一键连接并投屏到车机",
            if (ProjectionService.isRunning) palette.accentRed else palette.accentCyan,
            Color.WHITE,
            14
        ) {
            if (ProjectionService.isRunning) {
                settings.activeIndependentSession = false
                stopService(Intent(this, ProjectionService::class.java))
            } else {
                startIndependentCarSession(ProjectionService.MODE_USB_ADB)
            }
        }.apply {
            setTypeface(null, Typeface.BOLD)
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.4f).apply {
                marginEnd = CarUiHelper.dp(this@MainActivity, 8)
            }
        }
        homeMainBtn = btnMainCast

        val btnOrient = CarUiHelper.makePillButton(
            this,
            if (resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE) "切竖屏" else "横屏模式",
            Color.parseColor("#334155"),
            Color.WHITE,
            14
        ) { toggleOrientation() }.apply {
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.7f).apply {
                marginEnd = CarUiHelper.dp(this@MainActivity, 8)
            }
        }

        val btnPseudoOff = CarUiHelper.makePillButton(
            this,
            "黑屏省电",
            Color.parseColor("#1E293B"),
            Color.parseColor("#93C5FD"),
            14
        ) { enterPseudoScreenOffMode() }.apply {
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.7f)
        }
        actionRow.addView(btnMainCast)
        actionRow.addView(btnOrient)
        actionRow.addView(btnPseudoOff)
        hero.addView(actionRow)

        root.addView(hero)
        root.addView(CarUiHelper.spacer(this, 14))

        // 四大车载场景快捷卡片
        root.addView(CarUiHelper.makeSectionHeader(this, palette, "车载快捷场景（长按导航/音乐可切换默认应用）"))
        val naviApp = if (settings.preferredNaviPackage.isNotEmpty()) CarAppCatalog.getAppInfo(this, settings.preferredNaviPackage) else null
        val musicApp = if (settings.preferredMusicPackage.isNotEmpty()) CarAppCatalog.getAppInfo(this, settings.preferredMusicPackage) else null

        val gridRow1 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val naviTile = buildQuickTile(
            "地图导航",
            if (naviApp != null) "默认: ${naviApp.label}" else "高德 / 百度 / 腾讯地图",
            Color.parseColor("#0EA5E9")
        ) {
            val pkg = CarAppCatalog.launchFirstInstalled(this, CarAppCatalog.NAVI_PACKAGES, settings.preferredNaviPackage)
            if (pkg == null) toast("未检测到高德/百度/腾讯地图，请在【应用】中添加或打开")
        }
        naviTile.setOnLongClickListener {
            showPickDefaultAppDialog("选择默认车载导航", CarAppCatalog.NAVI_PACKAGES, isMusic = false)
            true
        }
        gridRow1.addView(naviTile, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginEnd = CarUiHelper.dp(this@MainActivity, 10)
        })

        val musicTile = buildQuickTile(
            "车载音乐",
            if (musicApp != null) "默认: ${musicApp.label}" else "Spotify / 网易云 / QQ / 酷狗",
            Color.parseColor("#10B981")
        ) {
            if (settings.preferredMusicPackage.isNotEmpty()) {
                if (!CarAppCatalog.launchPackage(this, settings.preferredMusicPackage)) {
                    showPickDefaultAppDialog("选择车载音乐应用", CarAppCatalog.MUSIC_PACKAGES, isMusic = true)
                }
            } else {
                val installedMusic = CarAppCatalog.getInstalledFromList(this, CarAppCatalog.MUSIC_PACKAGES)
                when {
                    installedMusic.size == 1 -> CarAppCatalog.launchPackage(this, installedMusic[0].packageName)
                    installedMusic.size > 1 -> showPickDefaultAppDialog("选择车载音乐应用 (含 Spotify)", CarAppCatalog.MUSIC_PACKAGES, isMusic = true, launchAfterPick = true)
                    else -> toast("未检测到 Spotify/网易云/QQ音乐等，请在【应用】中添加手机应用")
                }
            }
        }
        musicTile.setOnLongClickListener {
            showPickDefaultAppDialog("设置默认车载音乐", CarAppCatalog.MUSIC_PACKAGES, isMusic = true)
            true
        }
        gridRow1.addView(musicTile, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        root.addView(gridRow1)

        root.addView(CarUiHelper.spacer(this, 10))
        val gridRow2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        gridRow2.addView(buildQuickTile("电话拨号", "打开系统拨号盘", Color.parseColor("#8B5CF6")) {
            try {
                startActivity(Intent(Intent.ACTION_DIAL, Uri.parse("tel:")))
            } catch (_: Throwable) {
                toast("无法打开系统拨号")
            }
        }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginEnd = CarUiHelper.dp(this@MainActivity, 10)
        })
        gridRow2.addView(buildQuickTile("CarWith / ICCOA", "启动互联组件或查看引导", Color.parseColor("#F59E0B")) {
            val pkg = CarAppCatalog.launchFirstInstalled(this, CarAppCatalog.CARLINK_PACKAGES)
            if (pkg == null) {
                switchTab(TAB_CONNECT)
                toast("未装独立 CarWith，已切换到车机连接引导页")
            }
        }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        root.addView(gridRow2)

        // 用户自定义添加的手机应用快捷栏
        root.addView(CarUiHelper.spacer(this, 12))
        val pinnedHeaderRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        pinnedHeaderRow.addView(CarUiHelper.makeSectionHeader(this, palette, "我的手机应用（长按可移除）").apply {
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        })
        pinnedHeaderRow.addView(CarUiHelper.makePillButton(this, "+ 添加手机应用", palette.accentBlue, Color.WHITE, 10) {
            showAddPhoneAppsDialog()
        })
        root.addView(pinnedHeaderRow)
        root.addView(CarUiHelper.spacer(this, 6))
        root.addView(buildPinnedAppsStrip())

        root.addView(CarUiHelper.spacer(this, 14))

        val infoCard = CarUiHelper.makeCard(this, palette, 14)
        val a11yOk = TouchAccessibilityService.isEnabledInSystem(this)
        val resLabel = if (settings.resolutionPreset == AppSettings.RES_AUTO) "跟随车机协商" else settings.resolutionPreset
        infoCard.addView(TextView(this).apply {
            text = "当前配置 · 分辨率: $resLabel  |  帧率: ${settings.maxFps} FPS  |  目标: ${settings.lastHost}:${settings.lastPort}"
            textSize = 12f
            setTextColor(palette.textSecondary)
        })
        infoCard.addView(CarUiHelper.spacer(this, 8))
        infoCard.addView(TextView(this).apply {
            text = if (a11yOk) "✓ 车机触控反控（无障碍服务）已激活" else "⚠ 触控反控尚未开启（点此一键前往无障碍设置开启）"
            textSize = 13f
            setTextColor(if (a11yOk) palette.accentGreen else palette.accentAmber)
            setOnClickListener {
                if (!a11yOk) {
                    try { startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) } catch (_: Throwable) {}
                }
            }
        })
        root.addView(infoCard)

        scroll.addView(root)
        updateClockViews()
        return scroll
    }

    private fun buildQuickTile(title: String, sub: String, accent: Int, onClick: () -> Unit): View {
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = CarUiHelper.dp(this@MainActivity, 14)
            setPadding(pad, pad, pad, pad)
            background = CarUiHelper.roundRect(this@MainActivity, palette.bgCard, 16, palette.borderCard, 1)
            setOnClickListener { onClick() }
        }
        val bar = View(this).apply {
            layoutParams = LinearLayout.LayoutParams(CarUiHelper.dp(this@MainActivity, 32), CarUiHelper.dp(this@MainActivity, 4)).apply {
                bottomMargin = CarUiHelper.dp(this@MainActivity, 10)
            }
            background = CarUiHelper.roundRect(this@MainActivity, accent, 2)
        }
        card.addView(bar)
        card.addView(TextView(this).apply {
            text = title
            textSize = 16f
            setTypeface(null, Typeface.BOLD)
            setTextColor(palette.textPrimary)
        })
        card.addView(TextView(this).apply {
            text = sub
            textSize = 12f
            setTextColor(palette.textSecondary)
            setPadding(0, CarUiHelper.dp(this@MainActivity, 4), 0, 0)
        })
        return card
    }

    // =========================================================================
    // TAB 1: 极简双卡连接模式选择页 (无弹窗直选 · 参考 P4)
    // =========================================================================
    private fun buildConnectPage(): View {
        val scroll = ScrollView(this)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = CarUiHelper.dp(this@MainActivity, 16)
            setPadding(pad, CarUiHelper.dp(this@MainActivity, 18), pad, pad)
        }

        // 顶部居中标题与副标题 (P4 风格)
        val headerBox = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, CarUiHelper.dp(this@MainActivity, 6), 0, CarUiHelper.dp(this@MainActivity, 16))
        }
        headerBox.addView(TextView(this).apply {
            text = "选择连接模式"
            textSize = 22f
            setTypeface(null, Typeface.BOLD)
            setTextColor(palette.textPrimary)
            gravity = Gravity.CENTER
        })
        headerBox.addView(TextView(this).apply {
            text = "通过 USB 数据线直连 WinCE 车机，点击卡片即可连接"
            textSize = 12f
            setTextColor(palette.textSecondary)
            gravity = Gravity.CENTER
            setPadding(0, CarUiHelper.dp(this@MainActivity, 6), 0, CarUiHelper.dp(this@MainActivity, 10))
        })
        val tvUsb = TextView(this).apply {
            text = "USB 状态检测中..."
            textSize = 11.5f
            setTextColor(palette.accentCyan)
            gravity = Gravity.CENTER
            val hPad = CarUiHelper.dp(this@MainActivity, 14)
            val vPad = CarUiHelper.dp(this@MainActivity, 5)
            setPadding(hPad, vPad, hPad, vPad)
            background = CarUiHelper.roundRect(this@MainActivity, palette.bgCard, 20, palette.borderCard, 1)
        }
        connectUsbStatus = tvUsb
        headerBox.addView(tvUsb)
        root.addView(headerBox)

        // 双卡横向并排 (左：独立车机模式翡翠绿边框 / 右：屏幕镜像模式沉稳边框)
        val cardsRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
        }
        cardsRow.addView(
            buildConnectModeCard(
                iconRes = R.drawable.ic_mode_car,
                title = "独立车机模式",
                subtitle = "USB 有线直连车机\n导航、音乐卡片独立显示",
                borderColor = Color.parseColor("#10B981"),
                borderWidthDp = 2
            ) {
                saveHostPortFromInputs()
                startIndependentCarSession(ProjectionService.MODE_USB_ADB)
            },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                marginEnd = CarUiHelper.dp(this@MainActivity, 10)
            }
        )
        cardsRow.addView(
            buildConnectModeCard(
                iconRes = R.drawable.ic_mode_mirror,
                title = "屏幕镜像模式",
                subtitle = "同步手机当前画面\n支持车机无障碍触控反控",
                borderColor = palette.borderCard,
                borderWidthDp = 1
            ) {
                saveHostPortFromInputs()
                requestScreenCapture(ProjectionService.MODE_USB_ADB)
            },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f)
        )
        root.addView(cardsRow)

        // 运行中时显示快捷纯黑熄屏 (直用高德车机) + 断开横幅
        val btnBlack = CarUiHelper.makePillButton(
            this, "手机纯黑熄屏模式（车机高德保持运行）", palette.bgCardAlt, palette.accentCyan, 13
        ) {
            enterPseudoScreenOffMode()
        }.apply {
            visibility = if (ProjectionService.isRunning) View.VISIBLE else View.GONE
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = CarUiHelper.dp(this@MainActivity, 12)
            }
        }
        connectBlackScreenBtn = btnBlack
        root.addView(btnBlack)

        val btnStop = CarUiHelper.makePillButton(
            this, "断开当前车机连接", palette.accentRed, Color.WHITE, 14
        ) {
            settings.activeIndependentSession = false
            stopService(Intent(this, ProjectionService::class.java))
        }.apply {
            visibility = if (ProjectionService.isRunning) View.VISIBLE else View.GONE
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = CarUiHelper.dp(this@MainActivity, 10)
            }
        }
        connectStopBtn = btnStop
        root.addView(btnStop)

        root.addView(CarUiHelper.spacer(this, 14))
        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "插入 USB 自动连接",
            "插上车机数据线自动启动独立互联，无需弹窗确认",
            settings.autoUsbConnect
        ) { checked ->
            settings.autoUsbConnect = checked
            toast(if (checked) "已开启：插入 USB 自动连接" else "已关闭自动连接，改为手动点卡片")
        })
        root.addView(CarUiHelper.spacer(this, 8))
        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "连上后自动进入手机黑屏省电",
            "OLED 纯黑熄屏防误触，无需按电源键即可熄屏直用原厂高德车机，双击唤醒",
            settings.autoBlackScreen
        ) { checked ->
            settings.autoBlackScreen = checked
            toast(if (checked) "已开启：连接车机后自动进入纯黑熄屏模式" else "已关闭自动黑屏，可手动点击进入")
        })
        root.addView(CarUiHelper.spacer(this, 8))
        val hasMediaPerm = CarMediaListenerService.hasNotificationAccess(this)
        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "车载音乐歌名与封面同步",
            "实时读取 QQ音乐/网易云/汽水等正在播放信息",
            if (hasMediaPerm) "已开启" else "去开启"
        ) {
            try {
                startActivity(Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS))
            } catch (_: Throwable) {
                toast("请在系统设置搜索「通知使用权」并勾选 ZCarlink+")
            }
        })
        root.addView(CarUiHelper.spacer(this, 8))
        val a11yOk = TouchAccessibilityService.isEnabledInSystem(this)
        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "触控反控无障碍（独立进程防关闭）",
            "镜像模式反控手机，退出主界面后无障碍保持开启",
            if (a11yOk) "已开启" else "去开启"
        ) {
            try { startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) } catch (_: Throwable) {}
        })

        root.addView(CarUiHelper.makeSectionHeader(this, palette, "Wi-Fi 无线 / ADB 端口转发"))
        val wifiCard = CarUiHelper.makeCard(this, palette, 14)
        val inputRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val etHost = EditText(this).apply {
            hint = "车机 IP (如 192.168.43.100)"
            setText(settings.lastHost)
            setTextColor(palette.textPrimary)
            setHintTextColor(palette.textSecondary)
            background = CarUiHelper.roundRect(this@MainActivity, palette.bgCardAlt, 10)
            setPadding(CarUiHelper.dp(this@MainActivity, 12), CarUiHelper.dp(this@MainActivity, 10),
                CarUiHelper.dp(this@MainActivity, 12), CarUiHelper.dp(this@MainActivity, 10))
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.8f).apply {
                marginEnd = CarUiHelper.dp(this@MainActivity, 8)
            }
        }
        connectHostInput = etHost
        val etPort = EditText(this).apply {
            hint = "端口"
            setText(settings.lastPort.toString())
            setTextColor(palette.textPrimary)
            setHintTextColor(palette.textSecondary)
            background = CarUiHelper.roundRect(this@MainActivity, palette.bgCardAlt, 10)
            setPadding(CarUiHelper.dp(this@MainActivity, 12), CarUiHelper.dp(this@MainActivity, 10),
                CarUiHelper.dp(this@MainActivity, 12), CarUiHelper.dp(this@MainActivity, 10))
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.8f)
        }
        connectPortInput = etPort
        inputRow.addView(etHost)
        inputRow.addView(etPort)
        wifiCard.addView(inputRow)
        wifiCard.addView(CarUiHelper.spacer(this, 10))

        val wifiBtnRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        wifiBtnRow.addView(CarUiHelper.makePillButton(this, "自动搜索车机", palette.bgCardAlt, palette.textPrimary) {
            triggerWifiDiscover(silent = false)
        }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginEnd = CarUiHelper.dp(this@MainActivity, 8)
        })
        wifiBtnRow.addView(CarUiHelper.makePillButton(this, "立即 TCP 投屏", palette.accentGreen) {
            saveHostPortFromInputs()
            requestScreenCapture(ProjectionService.MODE_TCP)
        }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        wifiCard.addView(wifiBtnRow)
        root.addView(wifiCard)

        root.addView(CarUiHelper.makeSectionHeader(this, palette, "经典蓝牙 SPP 握手协同"))
        val btCard = CarUiHelper.makeCard(this, palette, 14)
        btCard.addView(TextView(this).apply {
            text = "已与 WinCE 6 车机蓝牙配对后，可通过蓝牙 SPP 自动握手获取车机投屏端口，声音建议走原车蓝牙 A2DP。"
            textSize = 12f
            setTextColor(palette.textSecondary)
        })
        btCard.addView(CarUiHelper.spacer(this, 8))
        btCard.addView(CarUiHelper.makePillButton(this, "选择已配对车机蓝牙发起 SPP 握手", palette.bgCardAlt, palette.textPrimary) {
            showPairedBluetoothDialog()
        })
        root.addView(btCard)

        if (settings.carWithHintEnabled) {
            root.addView(CarUiHelper.makeSectionHeader(this, palette, "小米 CarWith / ICCOA 兼容通道"))
            val cwCard = CarUiHelper.makeCard(this, palette, 14)
            cwCard.addView(TextView(this).apply {
                text = "• 小米 CarWith：打开手机热点让 WinCE 6 车机连入后，车机端已内置 CarLife 兼容四端口 (7240/8240/9240/9340)，可直接在 CarWith 中走 CarLife 兼容模式连接。\n• ICCOA CarLink：配合外部 USB 互联盒子时，请在车机 zcarlink.ini 将 IccoaMode 设为 1。"
                textSize = 12f
                setTextColor(palette.textSecondary)
            })
            root.addView(cwCard)
        }

        root.addView(CarUiHelper.makeSectionHeader(this, palette, "连接诊断日志"))
        val logCard = CarUiHelper.makeCard(this, palette, 12)
        val tvLog = TextView(this).apply {
            text = logLines.takeLast(12).joinToString("\n")
            textSize = 12f
            setTextColor(palette.textSecondary)
        }
        connectLogView = tvLog
        logCard.addView(tvLog)
        root.addView(logCard)

        scroll.addView(root)
        return scroll
    }

    // =========================================================================
    // TAB 2: 车载应用中心 (原生 GridView 视图复用 + 异步图标加载，300+ App 丝滑 0 卡顿)
    // =========================================================================
    private fun buildAppsPage(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = CarUiHelper.dp(this@MainActivity, 14)
            setPadding(pad, pad, pad, pad)
        }

        val topHeader = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        topHeader.addView(TextView(this).apply {
            text = "车载应用管理（长按添加到车机应用页 · 车机仅显示已添加项）"
            textSize = 12.5f
            setTextColor(palette.accentCyan)
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        })
        topHeader.addView(CarUiHelper.makePillButton(this, "+ 添加手机应用", palette.accentBlue, Color.WHITE, 10) {
            showAddPhoneAppsDialog()
        })
        root.addView(topHeader)
        root.addView(CarUiHelper.spacer(this, 10))

        val loadingTv = TextView(this).apply {
            text = "正在后台加载本机应用..."
            textSize = 14f
            gravity = Gravity.CENTER
            setTextColor(palette.textSecondary)
            setPadding(0, CarUiHelper.dp(this@MainActivity, 32), 0, 0)
        }
        root.addView(loadingTv)

        val cols = if (resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE) 5 else 4
        val grid = GridView(this).apply {
            numColumns = cols
            horizontalSpacing = CarUiHelper.dp(this@MainActivity, 8)
            verticalSpacing = CarUiHelper.dp(this@MainActivity, 10)
            stretchMode = GridView.STRETCH_COLUMN_WIDTH
            visibility = View.GONE
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                0,
                1f
            )
        }
        root.addView(grid)

        CarAppCatalog.queryLaunchableAppsAsync(this) { apps ->
            if (isFinishing || isDestroyed || currentTab != TAB_APPS) return@queryLaunchableAppsAsync
            loadingTv.visibility = View.GONE
            grid.visibility = View.VISIBLE
            val pinnedSet = settings.pinnedApps.toMutableSet()
            // 把用户已固定的应用置顶展示
            val sortedApps = apps.sortedWith(
                compareByDescending<CarAppCatalog.AppInfo> { pinnedSet.contains(it.packageName) }
            )
            val adapter = object : BaseAdapter() {
                override fun getCount(): Int = sortedApps.size
                override fun getItem(pos: Int): Any = sortedApps[pos]
                override fun getItemId(pos: Int): Long = pos.toLong()
                override fun getView(pos: Int, convertView: View?, parent: ViewGroup?): View {
                    val app = sortedApps[pos]
                    val isPinned = pinnedSet.contains(app.packageName)
                    val cell: LinearLayout
                    val iv: ImageView
                    val tv: TextView
                    if (convertView is LinearLayout && convertView.childCount == 2) {
                        cell = convertView
                        iv = cell.getChildAt(0) as ImageView
                        tv = cell.getChildAt(1) as TextView
                    } else {
                        cell = LinearLayout(this@MainActivity).apply {
                            orientation = LinearLayout.VERTICAL
                            gravity = Gravity.CENTER_HORIZONTAL
                            val p = CarUiHelper.dp(this@MainActivity, 10)
                            setPadding(p, p, p, p)
                        }
                        iv = ImageView(this@MainActivity).apply {
                            val sz = CarUiHelper.dp(this@MainActivity, 44)
                            layoutParams = LinearLayout.LayoutParams(sz, sz)
                        }
                        tv = TextView(this@MainActivity).apply {
                            textSize = 11f
                            maxLines = 1
                            gravity = Gravity.CENTER
                            setPadding(0, CarUiHelper.dp(this@MainActivity, 6), 0, 0)
                        }
                        cell.addView(iv)
                        cell.addView(tv)
                    }

                    cell.background = CarUiHelper.roundRect(
                        this@MainActivity,
                        palette.bgCard,
                        14,
                        if (isPinned) palette.accentCyan else palette.borderCard,
                        1
                    )
                    tv.text = if (isPinned) "★ ${app.label}" else app.label
                    tv.setTextColor(palette.textPrimary)

                    iv.tag = app.packageName
                    val cachedBmp = CarAppCatalog.getCachedIcon(app.packageName)
                    if (cachedBmp != null) {
                        iv.setImageBitmap(cachedBmp)
                    } else {
                        iv.setImageResource(R.drawable.ic_stat_carlink)
                        CarAppCatalog.loadIconAsync(this@MainActivity, app.packageName) { bmp ->
                            if (bmp != null && iv.tag == app.packageName && !isFinishing && !isDestroyed) {
                                iv.setImageBitmap(bmp)
                            }
                        }
                    }

                    cell.setOnClickListener {
                        if (!CarAppCatalog.launchPackage(this@MainActivity, app.packageName)) {
                            toast("无法启动 ${app.label}")
                        }
                    }
                    cell.setOnLongClickListener {
                        togglePinApp(app.packageName, app.label)
                        true
                    }
                    return cell
                }
            }
            grid.adapter = adapter
        }

        return root
    }

    /** 渲染用户已添加的自定义手机应用网格条 (异步加载 96x96 小图标，零卡顿) */
    private fun buildPinnedAppsStrip(): View {
        val container = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val pinnedEntries = settings.pinnedApps.mapNotNull { CarAppCatalog.getAppInfo(this, it) }

        if (pinnedEntries.isEmpty()) {
            val emptyCard = CarUiHelper.makeCard(this, palette, 14).apply {
                setOnClickListener { showAddPhoneAppsDialog() }
            }
            emptyCard.addView(TextView(this).apply {
                text = "尚未添加自定义手机应用 · 点击此处或右上角“+ 添加手机应用”把 Spotify、微信、抖音等常用软件放到车机首页"
                textSize = 13f
                setTextColor(palette.textSecondary)
            })
            container.addView(emptyCard)
            return container
        }

        val cols = if (resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE) 5 else 4
        var row: LinearLayout? = null
        pinnedEntries.forEachIndexed { index, app ->
            if (index % cols == 0) {
                row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    layoutParams = LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                    ).apply { bottomMargin = CarUiHelper.dp(this@MainActivity, 8) }
                }
                container.addView(row)
            }
            val tile = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_HORIZONTAL
                val p = CarUiHelper.dp(this@MainActivity, 10)
                setPadding(p, p, p, p)
                background = CarUiHelper.roundRect(this@MainActivity, palette.bgCard, 14, palette.accentCyan, 1)
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                    marginEnd = if ((index + 1) % cols == 0) 0 else CarUiHelper.dp(this@MainActivity, 8)
                }
                setOnClickListener { CarAppCatalog.launchPackage(this@MainActivity, app.packageName) }
                setOnLongClickListener {
                    safeShowDialog(
                        AlertDialog.Builder(this@MainActivity)
                            .setTitle("移除车载应用")
                            .setMessage("是否将「${app.label}」从车载快捷栏移除？")
                            .setPositiveButton("移除") { _, _ ->
                                settings.pinnedApps = settings.pinnedApps.filterNot { it == app.packageName }
                                switchTab(currentTab)
                            }
                            .setNegativeButton("取消", null)
                    )
                    true
                }
            }
            val iv = ImageView(this).apply {
                val sz = CarUiHelper.dp(this@MainActivity, 42)
                layoutParams = LinearLayout.LayoutParams(sz, sz)
                tag = app.packageName
                setImageResource(R.drawable.ic_stat_carlink)
            }
            CarAppCatalog.loadIconAsync(this, app.packageName) { bmp ->
                if (bmp != null && iv.tag == app.packageName && !isFinishing && !isDestroyed) {
                    iv.setImageBitmap(bmp)
                }
            }
            val tv = TextView(this).apply {
                text = app.label
                textSize = 11f
                maxLines = 1
                gravity = Gravity.CENTER
                setTextColor(palette.textPrimary)
                setPadding(0, CarUiHelper.dp(this@MainActivity, 5), 0, 0)
            }
            tile.addView(iv)
            tile.addView(tv)
            row?.addView(tile)
        }
        val rem = pinnedEntries.size % cols
        if (rem != 0 && row != null) {
            for (i in 0 until (cols - rem)) {
                row?.addView(View(this), LinearLayout.LayoutParams(0, 1, 1f))
            }
        }
        return container
    }

    /** 异步弹出多选框，绝不阻塞主线程 */
    private fun showAddPhoneAppsDialog() {
        CarAppCatalog.queryLaunchableAppsAsync(this) { allApps ->
            if (isFinishing || isDestroyed) return@queryLaunchableAppsAsync
            if (allApps.isEmpty()) {
                toast("未扫描到可添加的手机应用")
                return@queryLaunchableAppsAsync
            }
            val currentPinned = settings.pinnedApps.toMutableSet()
            val labels = allApps.map { it.label }.toTypedArray()
            val checked = BooleanArray(allApps.size) { idx -> currentPinned.contains(allApps[idx].packageName) }

            safeShowDialog(
                AlertDialog.Builder(this)
                    .setTitle("添加手机应用到车载桌面")
                    .setMultiChoiceItems(labels, checked) { _, which, isChecked ->
                        val pkg = allApps[which].packageName
                        if (isChecked) currentPinned.add(pkg) else currentPinned.remove(pkg)
                    }
                    .setPositiveButton("保存") { _, _ ->
                        val ordered = allApps.map { it.packageName }.filter { currentPinned.contains(it) }
                        settings.pinnedApps = ordered
                        toast("已更新车载应用 (${ordered.size} 个)")
                        switchTab(currentTab)
                    }
                    .setNegativeButton("取消", null)
            )
        }
    }

    private fun togglePinApp(pkg: String, label: String) {
        val list = settings.pinnedApps.toMutableList()
        if (list.contains(pkg)) {
            list.remove(pkg)
            toast("已从车载首页移除: $label")
        } else {
            list.add(pkg)
            toast("已添加到车载首页: $label")
        }
        settings.pinnedApps = list
        switchTab(currentTab)
    }

    private fun showPickDefaultAppDialog(
        title: String,
        presetPackages: List<String>,
        isMusic: Boolean,
        launchAfterPick: Boolean = false
    ) {
        val installed = CarAppCatalog.getInstalledFromList(this, presetPackages)
        if (installed.isEmpty()) {
            toast("未检测到预设应用，你可以点击“+ 添加手机应用”手动添加任意 App")
            return
        }
        val labels = (listOf("自动识别") + installed.map { it.label }).toTypedArray()
        safeShowDialog(
            AlertDialog.Builder(this)
                .setTitle(title)
                .setItems(labels) { _, which ->
                    val chosenPkg = if (which == 0) "" else installed[which - 1].packageName
                    if (isMusic) {
                        settings.preferredMusicPackage = chosenPkg
                    } else {
                        settings.preferredNaviPackage = chosenPkg
                    }
                    toast("已设为默认: ${labels[which]}")
                    if (launchAfterPick && chosenPkg.isNotEmpty()) {
                        CarAppCatalog.launchPackage(this, chosenPkg)
                    }
                    switchTab(currentTab)
                }
        )
    }

    // =========================================================================
    // TAB 3: 完整设置中心
    // =========================================================================
    private fun buildSettingsPage(): View {
        val scroll = ScrollView(this)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = CarUiHelper.dp(this@MainActivity, 16)
            setPadding(pad, pad, pad, pad)
        }

        root.addView(CarUiHelper.makeSectionHeader(this, palette, "显示与投屏画质 (针对 <128MB 车机优化)"))

        val resName = when (settings.resolutionPreset) {
            AppSettings.RES_640x360 -> "640×360 (极速省内存)"
            AppSettings.RES_800x480 -> "800×480 (经典推荐)"
            AppSettings.RES_1024x600 -> "1024×600 (高清)"
            else -> "跟随车机自动协商"
        }
        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "投屏分辨率", "分辨率越低，WinCE 6 帧率越流畅、内存占用越低", resName
        ) {
            val labels = arrayOf("跟随车机自动协商 (推荐)", "640×360 (极速省内存)", "800×480 (主流车机)", "1024×600 (高清大屏)")
            val vals = arrayOf(AppSettings.RES_AUTO, AppSettings.RES_640x360, AppSettings.RES_800x480, AppSettings.RES_1024x600)
            safeShowDialog(
                AlertDialog.Builder(this)
                    .setTitle("选择投屏分辨率")
                    .setItems(labels) { _, which ->
                        settings.resolutionPreset = vals[which]
                        toast("已切换分辨率: ${labels[which]}（下次投屏生效）")
                        switchTab(TAB_SETTINGS)
                    }
            )
        })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "目标刷新率上限", "支持 30~60 FPS 高刷管线，老旧芯片建议 30 FPS", "${settings.maxFps} FPS"
        ) {
            val labels = arrayOf("20 FPS (节能省电)", "30 FPS (流畅推荐)", "45 FPS (高刷顺滑)", "60 FPS (极速满帧)")
            val vals = intArrayOf(20, 30, 45, 60)
            safeShowDialog(
                AlertDialog.Builder(this)
                    .setTitle("选择投屏刷新率")
                    .setItems(labels) { _, which ->
                        settings.maxFps = vals[which]
                        toast("已设置刷新率上限: ${vals[which]} FPS")
                        switchTab(TAB_SETTINGS)
                    }
            )
        })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "界面配色主题", "深邃夜色减少夜间驾驶眩光",
            if (settings.themeMode == AppSettings.THEME_DARK) "深邃夜色" else "清朗日间"
        ) {
            val labels = arrayOf("深邃夜色 (车载推荐)", "清朗日间")
            val vals = arrayOf(AppSettings.THEME_DARK, AppSettings.THEME_LIGHT)
            safeShowDialog(
                AlertDialog.Builder(this)
                    .setTitle("选择界面主题")
                    .setItems(labels) { _, which ->
                        settings.themeMode = vals[which]
                        buildRootLayout()
                    }
            )
        })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "横屏 Dock 导航栏位置", "选择主驾更顺手的一侧停靠",
            if (settings.dockSide == AppSettings.DOCK_LEFT) "左侧 (主驾)" else "右侧"
        ) {
            val labels = arrayOf("左侧 (左舵主驾推荐)", "右侧")
            val vals = arrayOf(AppSettings.DOCK_LEFT, AppSettings.DOCK_RIGHT)
            safeShowDialog(
                AlertDialog.Builder(this)
                    .setTitle("横屏 Dock 停靠位置")
                    .setItems(labels) { _, which ->
                        settings.dockSide = vals[which]
                        buildRootLayout()
                    }
            )
        })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "保持屏幕常亮", "使用车载界面时防止手机自动息屏断开",
            settings.keepScreenOn
        ) { checked ->
            settings.keepScreenOn = checked
            applyScreenFlags()
        })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "硬件视频编码 (MediaCodec H.264)",
            "车机支持通用硬件解码时自动启用 H.264 硬件编解码，不支持时无缝回退 Tile-RLE / MJPEG",
            settings.hwVideoEncode
        ) { checked ->
            settings.hwVideoEncode = checked
            toast(if (checked) "已开启硬件 H.264 自适应编码" else "已关闭硬件 H.264（仅用 Tile-RLE/MJPEG）")
        })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "息屏保活 (WakeLock + Wi-Fi 锁 + 心跳)",
            "手机息屏后保持 CPU/Wi-Fi 不断连，亮屏秒级恢复画面无需重连",
            settings.screenOffKeepAlive
        ) { checked ->
            settings.screenOffKeepAlive = checked
            toast(if (checked) "已开启息屏保活（下次启动投屏生效）" else "已关闭息屏保活")
        })
        root.addView(CarUiHelper.spacer(this, 8))

        val batteryIgnored = isBatteryOptimizationIgnored()
        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "后台电池优化白名单 (防息屏查杀)",
            "允许应用在息屏/后台持续运行，避免小米/OPPO/vivo 等系统自动杀进程",
            if (batteryIgnored) "已豁免" else "去开启"
        ) { requestIgnoreBatteryOptimizations() })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "手机纯黑熄屏模式 (直用高德车机)",
            "AMOLED 全屏纯黑熄屏防误触、零烧屏，无需按电源键即可熄屏直用高德车机（双击唤醒）",
            "立即进入"
        ) { enterPseudoScreenOffMode() })

        root.addView(CarUiHelper.makeSectionHeader(this, palette, "车载应用、连接与权限设置"))

        val curMusicLabel = if (settings.preferredMusicPackage.isNotEmpty()) {
            CarAppCatalog.getAppInfo(this, settings.preferredMusicPackage)?.label ?: settings.preferredMusicPackage
        } else "自动匹配 (含 Spotify)"
        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "默认车载音乐应用", "支持 Spotify / 网易云 / QQ音乐 / 酷狗 / 汽水等", curMusicLabel
        ) { showPickDefaultAppDialog("选择默认车载音乐", CarAppCatalog.MUSIC_PACKAGES, isMusic = true) })
        root.addView(CarUiHelper.spacer(this, 8))

        val curNaviLabel = if (settings.preferredNaviPackage.isNotEmpty()) {
            CarAppCatalog.getAppInfo(this, settings.preferredNaviPackage)?.label ?: settings.preferredNaviPackage
        } else "自动匹配"
        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "默认车载导航应用", "支持高德地图 / 百度地图 / 腾讯地图", curNaviLabel
        ) { showPickDefaultAppDialog("选择默认车载导航", CarAppCatalog.NAVI_PACKAGES, isMusic = false) })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "管理自定义车载应用", "自由勾选手机上的任意 App 添加到车载首页", "已选 ${settings.pinnedApps.size} 个"
        ) { showAddPhoneAppsDialog() })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "插入 USB 自动连接", "插上车机数据线后自动启动车机互联",
            settings.autoUsbConnect
        ) { checked -> settings.autoUsbConnect = checked })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "插线自动弹窗提示", "未开自动连接时，插入 USB 线后弹出快捷引导",
            settings.autoUsbPrompt
        ) { checked -> settings.autoUsbPrompt = checked })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "启动自动搜索车机", "打开 App 时自动在局域网/USB 网段探测 WinCE 车机",
            settings.autoDiscoverOnStart
        ) { checked -> settings.autoDiscoverOnStart = checked })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeSwitchRow(
            this, palette, "显示 CarWith / ICCOA 连接指南", "在连接页展示小米 CarWith 与 ICCOA 兼容说明",
            settings.carWithHintEnabled
        ) { checked -> settings.carWithHintEnabled = checked })
        root.addView(CarUiHelper.spacer(this, 8))

        val a11yEnabled = TouchAccessibilityService.isEnabledInSystem(this)
        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "车机触控反控权限 (独立进程无障碍)", "已独立进程常驻防退出关闭；配合电池白名单更稳",
            if (a11yEnabled) "已开启" else "去开启"
        ) {
            try { startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) } catch (_: Throwable) {}
        })
        root.addView(CarUiHelper.spacer(this, 8))

        root.addView(CarUiHelper.makeChoiceRow(
            this, palette, "系统 USB 网络共享设置", "无 AOA 驱动的老车机可开启 USB 网络共享走有线高速投屏", "前往设置"
        ) { openTetheringSettings() })

        root.addView(CarUiHelper.makeSectionHeader(this, palette, "关于 ZCarlink+"))
        val aboutCard = CarUiHelper.makeCard(this, palette, 14)
        val abis = Build.SUPPORTED_ABIS.joinToString(", ")
        val verName = try {
            packageManager.getPackageInfo(packageName, 0).versionName ?: "?"
        } catch (_: Throwable) { "?" }
        aboutCard.addView(TextView(this).apply {
            text = "ZCarlink+ v$verName (通用硬解 H.264 + MJPEG · 独立车机版)\n" +
                "作者：EVOLZ\n" +
                "系统版本: Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})\n" +
                "设备架构: $abis (纯 64 位原生兼容)\n" +
                "协议支持: CEBridge H.264 硬编解 + MJPEG + Tile-RLE · USB ADB 直连"
            textSize = 12f
            setTextColor(palette.textSecondary)
        })

        // 关于页赞赏支持折叠卡 (默认收起，点击展开二维码)
        aboutCard.addView(CarUiHelper.spacer(this, 12))
        val donateDivider = View(this).apply {
            setBackgroundColor(palette.borderCard)
            layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 1)
        }
        aboutCard.addView(donateDivider)
        aboutCard.addView(CarUiHelper.spacer(this, 10))

        val donateImgWrap = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            background = CarUiHelper.roundRect(this@MainActivity, Color.WHITE, 12)
            val pad = CarUiHelper.dp(this@MainActivity, 8)
            setPadding(pad, pad, pad, pad)
            visibility = View.GONE
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = CarUiHelper.dp(this@MainActivity, 10)
            }
        }
        val donateImg = ImageView(this).apply {
            setImageResource(R.drawable.img_donate_qr)
            adjustViewBounds = true
            scaleType = ImageView.ScaleType.FIT_CENTER
            maxHeight = CarUiHelper.dp(this@MainActivity, 320)
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
        }
        donateImgWrap.addView(donateImg)

        val donateToggleBadge = TextView(this).apply {
            text = "展开 ▾"
            textSize = 12f
            setTypeface(null, Typeface.BOLD)
            setTextColor(Color.WHITE)
            background = CarUiHelper.roundRect(this@MainActivity, palette.accentAmber, 14)
            setPadding(
                CarUiHelper.dp(this@MainActivity, 12),
                CarUiHelper.dp(this@MainActivity, 5),
                CarUiHelper.dp(this@MainActivity, 12),
                CarUiHelper.dp(this@MainActivity, 5)
            )
        }
        val donateRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            isClickable = true
            setOnClickListener {
                val expanded = donateImgWrap.visibility == View.VISIBLE
                donateImgWrap.visibility = if (expanded) View.GONE else View.VISIBLE
                donateToggleBadge.text = if (expanded) "展开 ▾" else "收起 ▴"
            }
        }
        donateRow.addView(TextView(this).apply {
            text = "如果觉得对你有帮助，可以给作者赏杯奶茶"
            textSize = 13f
            setTypeface(null, Typeface.BOLD)
            setTextColor(palette.textPrimary)
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = CarUiHelper.dp(this@MainActivity, 10)
            }
        })
        donateRow.addView(donateToggleBadge)
        aboutCard.addView(donateRow)
        aboutCard.addView(donateImgWrap)

        aboutCard.addView(CarUiHelper.spacer(this, 12))
        aboutCard.addView(CarUiHelper.makePillButton(this, "恢复默认设置", palette.bgCardAlt, palette.textPrimary) {
            settings.resolutionPreset = AppSettings.RES_AUTO
            settings.maxFps = 30
            settings.themeMode = AppSettings.THEME_DARK
            settings.dockSide = AppSettings.DOCK_LEFT
            settings.autoUsbPrompt = false
            settings.autoDiscoverOnStart = true
            settings.keepScreenOn = true
            settings.screenOffKeepAlive = true
            settings.carWithHintEnabled = true
            CarAppCatalog.invalidateCache()
            toast("已恢复默认设置")
            buildRootLayout()
        })
        root.addView(aboutCard)

        scroll.addView(root)
        return scroll
    }

    // =========================================================================
    // 核心连接逻辑 (全部异步 IO，绝不阻塞主线程)
    // =========================================================================
    private fun startSmartConnect() {
        val acc = UsbTransportManager.findConnectedAccessory(this)
        if (acc != null) {
            if (UsbTransportManager.hasAccessoryPermission(this, acc)) {
                requestScreenCapture(ProjectionService.MODE_USB_AOA)
            } else {
                UsbTransportManager.requestAccessoryPermission(this, acc)
            }
            return
        }
        thread(name = "zcar-usb-check") {
            val usbNet = UsbTransportManager.findUsbTetheringNetwork()
            val usbPlugged = isUsbCablePlugged()
            uiHandler.post {
                if (isFinishing || isDestroyed) return@post
                if (usbNet != null) {
                    inspectUsbState(showDialog = true)
                } else if (usbPlugged) {
                    showUsbGuideDialog()
                } else {
                    requestScreenCapture(ProjectionService.MODE_TCP)
                }
            }
        }
    }

    /** 兼容 Android 10~17 的免权限 USB 数据线接入状态检测 (结合 ACTION_USB_STATE 与 BatteryManager) */
    private fun isUsbCablePlugged(): Boolean {
        if (lastUsbPlugged) return true
        return try {
            val bat = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            val plugged = bat?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0
            (plugged and BatteryManager.BATTERY_PLUGGED_USB) != 0
        } catch (_: Throwable) {
            false
        }
    }

    private fun triggerWifiDiscover(silent: Boolean) {
        if (!silent) appendLog("正在搜索局域网/USB 网段内的 WinCE 6 车机 (UDP 52889)...")
        var found = false
        ProtocolClient.discoverHeadUnits { ip, info ->
            if (!found) {
                found = true
                uiHandler.post {
                    if (isFinishing || isDestroyed) return@post
                    settings.lastHost = ip
                    connectHostInput?.setText(ip)
                    appendLog("自动发现车机: $ip ($info)")
                    if (!silent) toast("已发现 WinCE 车机: $ip")
                }
            }
        }
    }

    private fun saveHostPortFromInputs() {
        val h = connectHostInput?.text?.toString()?.trim()
        val p = connectPortInput?.text?.toString()?.trim()?.toIntOrNull()
        if (!h.isNullOrEmpty()) settings.lastHost = h
        if (p != null && p in 1024..65535) settings.lastPort = p
    }

    private fun handleLaunchIntent(intent: Intent) {
        val launchedByUsb = intent.action == UsbManager.ACTION_USB_ACCESSORY_ATTACHED
        if (launchedByUsb && settings.autoUsbConnect && !ProjectionService.isRunning) {
            inspectUsbState(showDialog = false)
        } else {
            refreshUsbTextsAsync()
        }
    }

    private fun inspectUsbState(showDialog: Boolean) {
        refreshUsbTextsAsync()

        val acc: UsbAccessory? = UsbTransportManager.findConnectedAccessory(this)
        if (acc != null) {
            if (UsbTransportManager.hasAccessoryPermission(this, acc)) {
                if (showDialog) showAoaConnectDialog()
            } else {
                appendLog("[USB] 正在请求 USB AOA 访问权限...")
                UsbTransportManager.requestAccessoryPermission(this, acc)
            }
            return
        }

        thread(name = "zcar-usb-inspect") {
            val usbNet = UsbTransportManager.findUsbTetheringNetwork()
            uiHandler.post {
                if (isFinishing || isDestroyed) return@post
                if (usbNet != null) {
                    appendLog("[USB] 已开启 USB 共享 (${usbNet.interfaceName}: ${usbNet.localIp})，探测车机中...")
                    var foundAny = false
                    ProtocolClient.discoverHeadUnits(
                        port = 52889,
                        timeoutMs = 2000,
                        targetBroadcasts = listOf(usbNet.broadcastIp, "255.255.255.255")
                    ) { ip, info ->
                        if (!foundAny) {
                            foundAny = true
                            uiHandler.post outerPost@{
                                if (isFinishing || isDestroyed) return@outerPost
                                settings.lastHost = ip
                                connectHostInput?.setText(ip)
                                appendLog("[USB共享] 自动发现 WinCE 车机: $ip ($info)")
                                if (showDialog) showUsbTetherConnectDialog(ip, usbNet.interfaceName)
                            }
                        }
                    }
                } else if (showDialog) {
                    showUsbGuideDialog()
                }
            }
        }
    }

    private fun refreshUsbTextsAsync() {
        val acc = UsbTransportManager.findConnectedAccessory(this)
        if (acc != null) {
            val s = "USB AOA 车机已就绪 (${acc.manufacturer} ${acc.model})"
            homeUsbSummary?.text = s
            connectUsbStatus?.text = s
            return
        }
        val pluggedSnapshot = isUsbCablePlugged()
        val hostSnapshot = settings.lastHost
        val portSnapshot = settings.lastPort
        thread(name = "zcar-net-check") {
            val usbNet = UsbTransportManager.findUsbTetheringNetwork()
            val summary = when {
                usbNet != null -> "USB 共享网络已就绪 (${usbNet.interfaceName}: ${usbNet.localIp})"
                pluggedSnapshot -> "USB 数据线已接入 · 推荐使用【USB ADB 直连投屏】"
                else -> "通道就绪 · Wi-Fi 目标 $hostSnapshot:$portSnapshot"
            }
            uiHandler.post {
                if (isFinishing || isDestroyed) return@post
                if (!ProjectionService.isRunning) {
                    homeUsbSummary?.text = summary
                }
                connectUsbStatus?.text = summary
            }
        }
    }

    private fun updateLiveStatusViews(running: Boolean, msg: String) {
        dockStatusDot?.background = CarUiHelper.roundRect(
            this,
            if (running) palette.accentGreen else palette.accentAmber,
            5
        )
        homeStatusBadge?.text = if (running) "● 投屏运行中" else "● 待连接车机"
        homeStatusBadge?.background = CarUiHelper.roundRect(
            this,
            if (running) palette.accentGreen else Color.parseColor("#334155"),
            20
        )
        homeMainBtn?.text = if (running) "停止车机投屏" else "一键连接并投屏到车机"
        homeMainBtn?.background = CarUiHelper.roundRect(
            this,
            if (running) palette.accentRed else palette.accentCyan,
            14
        )
        connectBlackScreenBtn?.visibility = if (running) View.VISIBLE else View.GONE
        connectStopBtn?.visibility = if (running) View.VISIBLE else View.GONE
        if (msg.isNotEmpty() && running) {
            homeUsbSummary?.text = msg
            connectUsbStatus?.text = "● $msg"
        }
    }

    private fun buildConnectModeCard(
        iconRes: Int,
        title: String,
        subtitle: String,
        borderColor: Int,
        borderWidthDp: Int,
        onClick: () -> Unit
    ): View {
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            val hPad = CarUiHelper.dp(this@MainActivity, 14)
            val vPad = CarUiHelper.dp(this@MainActivity, 24)
            setPadding(hPad, vPad, hPad, vPad)
            background = CarUiHelper.roundRect(
                this@MainActivity,
                palette.bgCard,
                18,
                borderColor,
                borderWidthDp
            )
            setOnClickListener { onClick() }
        }
        val iv = ImageView(this).apply {
            setImageResource(iconRes)
            scaleType = ImageView.ScaleType.FIT_CENTER
            val sz = CarUiHelper.dp(this@MainActivity, 44)
            layoutParams = LinearLayout.LayoutParams(sz, sz).apply {
                bottomMargin = CarUiHelper.dp(this@MainActivity, 14)
            }
        }
        card.addView(iv)
        card.addView(TextView(this).apply {
            text = title
            textSize = 16f
            setTypeface(null, Typeface.BOLD)
            setTextColor(palette.textPrimary)
            gravity = Gravity.CENTER
        })
        card.addView(TextView(this).apply {
            text = subtitle
            textSize = 11.5f
            setTextColor(palette.textSecondary)
            gravity = Gravity.CENTER
            setLineSpacing(CarUiHelper.dp(this@MainActivity, 2).toFloat(), 1.0f)
            setPadding(0, CarUiHelper.dp(this@MainActivity, 8), 0, 0)
        })
        return card
    }

    private fun updateClockViews() {
        val now = Date()
        val hm = SimpleDateFormat("HH:mm", Locale.getDefault()).format(now)
        val dateStr = SimpleDateFormat("MM月dd日 EEEE", Locale.CHINA).format(now)
        dockClockView?.text = hm
        homeTimeView?.text = hm
        homeDateView?.text = "$dateStr · ZCarlink+"
    }

    @SuppressLint("MissingPermission")
    private fun showPairedBluetoothDialog() {
        try {
            val bm = getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
            val adapter: BluetoothAdapter? = bm?.adapter
            val bonded = adapter?.bondedDevices?.toList() ?: emptyList()
            if (bonded.isEmpty()) {
                toast("未找到已配对蓝牙设备，请先在系统蓝牙中配对车机")
                return
            }
            val names = bonded.map { "${it.name ?: "未知设备"} (${it.address})" }.toTypedArray()
            safeShowDialog(
                AlertDialog.Builder(this)
                    .setTitle("选择已配对 WinCE 车机蓝牙")
                    .setItems(names) { _, which ->
                        val dev = bonded[which]
                        appendLog("[蓝牙] 正在向 ${dev.name} 发起 SPP 握手...")
                        BluetoothDiscoveryHelper.handshakeWithHeadUnit(this, dev) { res ->
                            uiHandler.post {
                                if (isFinishing || isDestroyed) return@post
                                appendLog("[蓝牙回执] $res")
                                toast("蓝牙握手结果: $res")
                            }
                        }
                    }
            )
        } catch (_: SecurityException) {
            toast("缺少蓝牙连接权限，请在系统应用权限中允许“附近设备”")
        } catch (t: Throwable) {
            toast("蓝牙初始化失败: ${t.message}")
        }
    }

    private fun showAoaConnectDialog() {
        safeShowDialog(
            AlertDialog.Builder(this)
                .setTitle("检测到 WinCE 车机 (USB AOA)")
                .setMessage("已通过原生 USB 配件模式识别到车机，是否立即授权录屏并开始投屏？")
                .setPositiveButton("立即 USB 投屏") { _, _ ->
                    requestScreenCapture(ProjectionService.MODE_USB_AOA)
                }
                .setNegativeButton("稍后", null)
        )
    }

    private fun showUsbTetherConnectDialog(headUnitIp: String, iface: String) {
        safeShowDialog(
            AlertDialog.Builder(this)
                .setTitle("已发现 USB 车机")
                .setMessage("已通过 USB 共享网络 ($iface) 自动识别到 WinCE 6 车机：\nIP: $headUnitIp\n\n是否立即开始投屏？")
                .setPositiveButton("立即连接投屏") { _, _ ->
                    settings.lastHost = headUnitIp
                    connectHostInput?.setText(headUnitIp)
                    requestScreenCapture(ProjectionService.MODE_TCP)
                }
                .setNegativeButton("取消", null)
        )
    }

    private fun showUsbGuideDialog() {
        safeShowDialog(
            AlertDialog.Builder(this)
                .setTitle("已检测到 USB 数据线接入")
                .setMessage(
                    "纯 USB 无 Wi-Fi 车机（如 WinCE 6.0 / SiRF 车机）推荐直接使用【USB ADB 直连投屏】：\n\n" +
                        "1. 确保手机【开发者选项 → USB 调试】已打开；\n" +
                        "2. 首次插线在手机弹窗勾选【一律允许使用这台计算机】并点允许；\n" +
                        "3. 点击下方【USB ADB 直连投屏】，车机将自动建立有线高速通道。"
                )
                .setPositiveButton("USB 独立车机互联 (推荐)") { _, _ ->
                    startIndependentCarSession(ProjectionService.MODE_USB_ADB)
                }
                .setNeutralButton("Wi-Fi / USB 共享") { _, _ ->
                    openTetheringSettings()
                }
                .setNegativeButton("取消", null)
        )
    }

    private fun openTetheringSettings() {
        try {
            val intent = Intent().apply {
                setClassName("com.android.settings", "com.android.settings.TetherSettings")
            }
            startActivity(intent)
        } catch (_: Throwable) {
            try {
                startActivity(Intent(Settings.ACTION_WIRELESS_SETTINGS))
            } catch (_: Throwable) {
                try { startActivity(Intent(Settings.ACTION_SETTINGS)) } catch (_: Throwable) {}
            }
        }
    }

    private fun isBatteryOptimizationIgnored(): Boolean {
        return try {
            val pm = getSystemService(POWER_SERVICE) as? PowerManager ?: return false
            pm.isIgnoringBatteryOptimizations(packageName)
        } catch (_: Throwable) {
            false
        }
    }

    @SuppressLint("BatteryLife")
    private fun requestIgnoreBatteryOptimizations() {
        if (isBatteryOptimizationIgnored()) {
            toast("已在系统电池优化白名单中，息屏后台保活已就绪")
            return
        }
        try {
            val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
                data = Uri.parse("package:$packageName")
            }
            startActivity(intent)
        } catch (_: Throwable) {
            try {
                startActivity(Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS))
            } catch (_: Throwable) {
                toast("请在系统设置 -> 应用管理中将 ZCarlink+ 设为“无限制/不优化电池”")
            }
        }
    }

    private fun enterPseudoScreenOffMode() {
        if (isFinishing || isDestroyed) return
        BlackScreenActivity.launch(this)
    }

    private fun toggleOrientation() {
        val isLand = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        requestedOrientation = if (isLand) {
            ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        } else {
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        }
    }

    private fun startIndependentCarSession(mode: String) {
        val svc = Intent(this, ProjectionService::class.java).apply {
            putExtra(ProjectionService.EXTRA_INDEPENDENT, true)
            putExtra(ProjectionService.EXTRA_MODE, mode)
            putExtra(ProjectionService.EXTRA_HOST, settings.lastHost)
            putExtra(ProjectionService.EXTRA_PORT, settings.lastPort)
        }
        try {
            startForegroundService(svc)
            appendLog("已启动独立车机互联 (127.0.0.1:${settings.lastPort}) · 手机车机互不影响")
        } catch (t: Throwable) {
            appendLog("[错误] 启动独立车机服务失败: ${t.message}")
            toast("启动独立车机服务失败，请检查通知权限后重试")
        }
    }

    private fun requestScreenCapture(mode: String) {
        pendingMode = mode
        try {
            val mpm = getSystemService(MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
            @Suppress("DEPRECATION")
            startActivityForResult(mpm.createScreenCaptureIntent(), REQ_MEDIA_PROJ)
        } catch (t: Throwable) {
            toast("无法调起屏幕录制授权: ${t.message}")
        }
    }

    private fun safeShowDialog(builder: AlertDialog.Builder) {
        if (isFinishing || isDestroyed) return
        try {
            dismissDialog()
            activeDialog = builder.show()
        } catch (_: Throwable) {
        }
    }

    private fun dismissDialog() {
        try { activeDialog?.dismiss() } catch (_: Throwable) {}
        activeDialog = null
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_MEDIA_PROJ) {
            if (resultCode == RESULT_OK && data != null) {
                val svc = Intent(this, ProjectionService::class.java).apply {
                    putExtra(ProjectionService.EXTRA_RESULT_CODE, resultCode)
                    putExtra(ProjectionService.EXTRA_RESULT_DATA, data)
                    putExtra(ProjectionService.EXTRA_MODE, pendingMode)
                    putExtra(ProjectionService.EXTRA_HOST, settings.lastHost)
                    putExtra(ProjectionService.EXTRA_PORT, settings.lastPort)
                }
                try {
                    startForegroundService(svc)
                    appendLog(
                        when (pendingMode) {
                            ProjectionService.MODE_USB_AOA -> "已启动 USB AOA 原生投屏"
                            ProjectionService.MODE_USB_ADB -> "已启动 USB ADB 有线监听 (127.0.0.1:${settings.lastPort})"
                            else -> "已启动投屏 -> ${settings.lastHost}:${settings.lastPort}"
                        }
                    )
                } catch (t: Throwable) {
                    appendLog("[错误] 启动投屏服务失败: ${t.message}")
                    toast("启动投屏服务失败，请检查通知权限后重试")
                }
            } else {
                appendLog("用户取消了屏幕录制授权")
            }
        }
    }

    private fun appendLog(msg: String) {
        val ts = SimpleDateFormat("HH:mm:ss", Locale.getDefault()).format(Date())
        logLines.add("[$ts] $msg")
        if (logLines.size > 40) logLines.removeAt(0)
        connectLogView?.text = logLines.takeLast(12).joinToString("\n")
    }

    private fun toast(msg: String) {
        if (!isFinishing && !isDestroyed) {
            try { Toast.makeText(this, msg, Toast.LENGTH_SHORT).show() } catch (_: Throwable) {}
        }
    }
}
