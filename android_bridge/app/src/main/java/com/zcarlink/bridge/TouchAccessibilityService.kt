package com.zcarlink.bridge

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.GestureDescription
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Path
import android.graphics.Point
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.view.Display
import android.view.KeyEvent
import android.view.WindowManager
import android.view.accessibility.AccessibilityEvent
import kotlin.math.hypot

/**
 * 独立进程 (:a11y) 触控反控无障碍服务 (解决退出/划掉主 App 时无障碍被系统关闭的问题!):
 *   1. 在 AndroidManifest 中配置 android:process=":a11y" + android:stopWithTask="false"，
 *      划掉/退出主 App 界面进程后，无障碍进程仍独立常驻，不会触发 MIUI/HyperOS 自动关闭无障碍
 *   2. 支持跨进程本地广播 ACTION_REMOTE_TOUCH / ACTION_REMOTE_KEY 低延迟分发手势
 *   3. 严格在主线程分发 dispatchGesture，自动反算竖屏黑边坐标，支持 Android 11+ setDisplayId
 */
class TouchAccessibilityService : AccessibilityService() {

    companion object {
        @Volatile var instance: TouchAccessibilityService? = null
            private set

        const val ACTION_REMOTE_TOUCH = "com.zcarlink.bridge.ACTION_REMOTE_TOUCH"
        const val ACTION_REMOTE_KEY = "com.zcarlink.bridge.ACTION_REMOTE_KEY"
        const val EXTRA_ACT = "act"
        const val EXTRA_X = "x"
        const val EXTRA_Y = "y"
        const val EXTRA_W = "w"
        const val EXTRA_H = "h"
        const val EXTRA_DISP = "disp"
        const val EXTRA_KEY = "key"

        private const val ACTION_DOWN = 0
        private const val ACTION_MOVE = 1
        private const val ACTION_UP = 2

        private var fallbackDownX = 0
        private var fallbackDownY = 0
        private var fallbackDownTime = 0L

        /** 跨进程精准判断系统设置中是否已启用本无障碍服务 */
        fun isEnabledInSystem(context: Context): Boolean {
            return try {
                val enabled = Settings.Secure.getString(
                    context.contentResolver,
                    Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES
                ) ?: ""
                enabled.contains(context.packageName) &&
                    enabled.contains(TouchAccessibilityService::class.java.simpleName)
            } catch (_: Throwable) {
                instance != null
            }
        }

        fun dispatchTouchUnified(
            context: Context?,
            action: Int,
            ceX: Int,
            ceY: Int,
            ceW: Int,
            ceH: Int,
            targetDisplayId: Int = Display.DEFAULT_DISPLAY
        ) {
            val svc = instance
            if (svc != null) {
                svc.handleRemoteTouch(action, ceX, ceY, ceW, ceH, targetDisplayId)
                return
            }
            // 若无障碍在独立进程 (:a11y) 运行，通过定向广播送达
            if (context != null && isEnabledInSystem(context)) {
                try {
                    val i = Intent(ACTION_REMOTE_TOUCH).setPackage(context.packageName).apply {
                        putExtra(EXTRA_ACT, action)
                        putExtra(EXTRA_X, ceX)
                        putExtra(EXTRA_Y, ceY)
                        putExtra(EXTRA_W, ceW)
                        putExtra(EXTRA_H, ceH)
                        putExtra(EXTRA_DISP, targetDisplayId)
                    }
                    context.sendBroadcast(i)
                    return
                } catch (_: Throwable) {}
            }
            // 无障碍未开启时，若已 Root 兜底走 su input
            val tx = ceX.coerceIn(0, ceW.coerceAtLeast(1) - 1)
            val ty = ceY.coerceIn(0, ceH.coerceAtLeast(1) - 1)
            when (action) {
                ACTION_DOWN -> {
                    fallbackDownX = tx
                    fallbackDownY = ty
                    fallbackDownTime = System.currentTimeMillis()
                }
                ACTION_UP -> {
                    val dist = hypot((tx - fallbackDownX).toDouble(), (ty - fallbackDownY).toDouble())
                    if (dist < 14.0) {
                        RootInputHelper.tap(targetDisplayId, tx, ty)
                    } else {
                        val dur = (System.currentTimeMillis() - fallbackDownTime).coerceIn(50L, 450L)
                        RootInputHelper.swipe(targetDisplayId, fallbackDownX, fallbackDownY, tx, ty, dur)
                    }
                }
            }
        }

        fun dispatchKeyUnified(
            context: Context?,
            keyCode: Int,
            targetDisplayId: Int = Display.DEFAULT_DISPLAY
        ) {
            val svc = instance
            if (svc != null && targetDisplayId == Display.DEFAULT_DISPLAY) {
                svc.handleRemoteKey(keyCode)
                return
            }
            if (context != null && targetDisplayId == Display.DEFAULT_DISPLAY && isEnabledInSystem(context)) {
                try {
                    val i = Intent(ACTION_REMOTE_KEY).setPackage(context.packageName).apply {
                        putExtra(EXTRA_KEY, keyCode)
                    }
                    context.sendBroadcast(i)
                    return
                } catch (_: Throwable) {}
            }
            val androidKey = when (keyCode) {
                1 -> KeyEvent.KEYCODE_HOME
                2 -> KeyEvent.KEYCODE_BACK
                4 -> KeyEvent.KEYCODE_MEDIA_NEXT
                5 -> KeyEvent.KEYCODE_MEDIA_PREVIOUS
                else -> return
            }
            RootInputHelper.keyEvent(targetDisplayId, androidKey)
        }
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private var downX = 0f
    private var downY = 0f
    private var downTime = 0L

    private val ipcReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            when (intent?.action) {
                ACTION_REMOTE_TOUCH -> {
                    handleRemoteTouch(
                        intent.getIntExtra(EXTRA_ACT, 0),
                        intent.getIntExtra(EXTRA_X, 0),
                        intent.getIntExtra(EXTRA_Y, 0),
                        intent.getIntExtra(EXTRA_W, 800),
                        intent.getIntExtra(EXTRA_H, 480),
                        intent.getIntExtra(EXTRA_DISP, Display.DEFAULT_DISPLAY)
                    )
                }
                ACTION_REMOTE_KEY -> {
                    handleRemoteKey(intent.getIntExtra(EXTRA_KEY, 0))
                }
            }
        }
    }

    override fun onServiceConnected() {
        super.onServiceConnected()
        instance = this
        val filter = IntentFilter().apply {
            addAction(ACTION_REMOTE_TOUCH)
            addAction(ACTION_REMOTE_KEY)
        }
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(ipcReceiver, filter, RECEIVER_NOT_EXPORTED)
            } else {
                registerReceiver(ipcReceiver, filter)
            }
        } catch (_: Throwable) {}
    }

    override fun onDestroy() {
        try { unregisterReceiver(ipcReceiver) } catch (_: Throwable) {}
        instance = null
        super.onDestroy()
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        // 划掉主 App 任务卡片时绝不关闭无障碍服务
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {}
    override fun onInterrupt() {}

    private fun getRealScreenSize(): Pair<Int, Int> {
        return try {
            val wm = getSystemService(Context.WINDOW_SERVICE) as WindowManager
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                val b = wm.currentWindowMetrics.bounds
                b.width().coerceAtLeast(1) to b.height().coerceAtLeast(1)
            } else {
                val pt = Point()
                @Suppress("DEPRECATION")
                wm.defaultDisplay.getRealSize(pt)
                pt.x.coerceAtLeast(1) to pt.y.coerceAtLeast(1)
            }
        } catch (_: Throwable) {
            val dm = resources.displayMetrics
            dm.widthPixels.coerceAtLeast(1) to dm.heightPixels.coerceAtLeast(1)
        }
    }

    private fun mapCoordinates(
        ceX: Int, ceY: Int, ceW: Int, ceH: Int, targetDisplayId: Int
    ): Pair<Float, Float> {
        val safeW = ceW.coerceAtLeast(1).toFloat()
        val safeH = ceH.coerceAtLeast(1).toFloat()
        if (targetDisplayId > Display.DEFAULT_DISPLAY) {
            return ceX.toFloat().coerceIn(0f, safeW - 1f) to ceY.toFloat().coerceIn(0f, safeH - 1f)
        }

        val (realW, realH) = getRealScreenSize()
        val srcAspect = realW.toFloat() / realH.toFloat()
        val dstAspect = safeW / safeH

        val sx: Float
        val sy: Float
        if (srcAspect < dstAspect - 0.05f) {
            val contentW = safeH * srcAspect
            val padX = (safeW - contentW) * 0.5f
            val nx = ((ceX - padX) / contentW).coerceIn(0f, 1f)
            val ny = (ceY / safeH).coerceIn(0f, 1f)
            sx = nx * (realW - 1)
            sy = ny * (realH - 1)
        } else if (srcAspect > dstAspect + 0.05f) {
            val contentH = safeW / srcAspect
            val padY = (safeH - contentH) * 0.5f
            val nx = (ceX / safeW).coerceIn(0f, 1f)
            val ny = ((ceY - padY) / contentH).coerceIn(0f, 1f)
            sx = nx * (realW - 1)
            sy = ny * (realH - 1)
        } else {
            sx = (ceX / safeW).coerceIn(0f, 1f) * (realW - 1)
            sy = (ceY / safeH).coerceIn(0f, 1f) * (realH - 1)
        }
        return sx to sy
    }

    fun handleRemoteTouch(
        action: Int,
        ceX: Int,
        ceY: Int,
        ceW: Int,
        ceH: Int,
        targetDisplayId: Int = Display.DEFAULT_DISPLAY
    ) {
        val (sx, sy) = mapCoordinates(ceX, ceY, ceW, ceH, targetDisplayId)

        when (action) {
            ACTION_DOWN -> {
                downX = sx
                downY = sy
                downTime = System.currentTimeMillis()
            }
            ACTION_UP -> {
                val dist = hypot((sx - downX).toDouble(), (sy - downY).toDouble())
                val isTap = dist < 16.0
                val dur = if (isTap) 45L else (System.currentTimeMillis() - downTime).coerceIn(60L, 500L)
                val x0 = downX
                val y0 = downY
                mainHandler.post {
                    val path = Path().apply {
                        moveTo(x0, y0)
                        if (!isTap) lineTo(sx, sy)
                    }
                    val stroke = GestureDescription.StrokeDescription(path, 0L, dur)
                    val builder = GestureDescription.Builder().addStroke(stroke)
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && targetDisplayId > Display.DEFAULT_DISPLAY) {
                        builder.setDisplayId(targetDisplayId)
                    }
                    val dispatched = try {
                        dispatchGesture(builder.build(), null, null)
                    } catch (_: Throwable) {
                        false
                    }
                    if (!dispatched) {
                        if (isTap) {
                            RootInputHelper.tap(targetDisplayId, sx.toInt(), sy.toInt())
                        } else {
                            RootInputHelper.swipe(targetDisplayId, x0.toInt(), y0.toInt(), sx.toInt(), sy.toInt(), dur)
                        }
                    }
                }
            }
            ACTION_MOVE -> {
            }
        }
    }

    fun handleRemoteKey(keyCode: Int) {
        mainHandler.post {
            when (keyCode) {
                1 -> performGlobalAction(GLOBAL_ACTION_HOME)
                2 -> performGlobalAction(GLOBAL_ACTION_BACK)
            }
        }
    }
}
