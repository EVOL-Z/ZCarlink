package com.zcarlink.bridge

import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView

/**
 * AMOLED 纯黑省电熄屏模式 (防误触 · 零烧屏 · 车机高德车机版持续全速运行):
 *   - 针对小米/三星等 OLED 屏幕：纯黑 #000000 像素硬件级熄灭 (0 nit、零漏光、零烧屏)
 *   - 保持系统处于唤醒未锁屏状态，彻底避开 Android 13+ 系统锁屏时钟 (19:56) 遮挡虚拟副屏，
 *     让原厂高德车机版在车机大屏上保持 100% 原生全功能触控与导航
 *   - 防口袋/杯架误触：单击仅微弱提示，500ms 内双击任意位置或连按两次返回即可恢复手机界面
 *   - 断开车机连接时收到 ACTION_CLOSE_BLACK_SCREEN 广播自动关闭，绝不卡死黑屏
 */
class BlackScreenActivity : Activity() {

    companion object {
        const val ACTION_CLOSE_BLACK_SCREEN = "com.zcarlink.bridge.ACTION_CLOSE_BLACK_SCREEN"

        fun launch(context: Context) {
            try {
                val i = Intent(context, BlackScreenActivity::class.java).apply {
                    addFlags(
                        Intent.FLAG_ACTIVITY_NEW_TASK or
                            Intent.FLAG_ACTIVITY_SINGLE_TOP or
                            Intent.FLAG_ACTIVITY_NO_ANIMATION
                    )
                }
                context.startActivity(i)
            } catch (_: Throwable) {
            }
        }

        fun closeIfOpen(context: Context) {
            try {
                context.sendBroadcast(
                    Intent(ACTION_CLOSE_BLACK_SCREEN).setPackage(context.packageName)
                )
            } catch (_: Throwable) {
            }
        }
    }

    private val handler = Handler(Looper.getMainLooper())
    private var hintView: TextView? = null
    private var lastTapMs = 0L
    private var lastBackMs = 0L

    private val hideHintTask = Runnable {
        hintView?.visibility = View.INVISIBLE
    }

    private val closeReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent?.action == ACTION_CLOSE_BLACK_SCREEN) {
                finishWithoutAnim()
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        window.setBackgroundDrawable(ColorDrawable(Color.BLACK))
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val lp = window.attributes
        lp.screenBrightness = 0.004f
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            lp.layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        window.attributes = lp

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            isClickable = true
            isFocusable = true
            keepScreenOn = true
        }

        val tv = TextView(this).apply {
            text = "纯黑省电熄屏运行中 · 车机高德保持在线\n双击屏幕任意位置唤醒手机"
            textSize = 13f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#334155"))
            visibility = View.VISIBLE
        }
        hintView = tv
        root.addView(
            tv,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        )

        root.setOnTouchListener { _, event ->
            if (event.action == MotionEvent.ACTION_DOWN) {
                val now = System.currentTimeMillis()
                if (now - lastTapMs <= 500L) {
                    finishWithoutAnim()
                } else {
                    lastTapMs = now
                    pulseHintBriefly()
                }
            }
            true
        }

        setContentView(root)
        applyImmersiveFullscreen()
        // 2.5 秒后彻底隐藏文字，确保全屏 100% 纯黑 #000000 (OLED 像素全灭，零烧屏)
        handler.postDelayed(hideHintTask, 2500L)

        try {
            val f = IntentFilter(ACTION_CLOSE_BLACK_SCREEN)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(closeReceiver, f, RECEIVER_NOT_EXPORTED)
            } else {
                registerReceiver(closeReceiver, f)
            }
        } catch (_: Throwable) {
        }
    }

    override fun onResume() {
        super.onResume()
        applyImmersiveFullscreen()
        if (!ProjectionService.isRunning) {
            finishWithoutAnim()
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersiveFullscreen()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            val now = System.currentTimeMillis()
            if (now - lastBackMs <= 800L) {
                finishWithoutAnim()
            } else {
                lastBackMs = now
                pulseHintBriefly()
            }
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onDestroy() {
        handler.removeCallbacksAndMessages(null)
        try { unregisterReceiver(closeReceiver) } catch (_: Throwable) {}
        super.onDestroy()
    }

    private fun pulseHintBriefly() {
        handler.removeCallbacks(hideHintTask)
        hintView?.visibility = View.VISIBLE
        handler.postDelayed(hideHintTask, 1400L)
    }

    private fun finishWithoutAnim() {
        try {
            finish()
            @Suppress("DEPRECATION")
            overridePendingTransition(0, 0)
        } catch (_: Throwable) {
        }
    }

    private fun applyImmersiveFullscreen() {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                window.setDecorFitsSystemWindows(false)
                window.insetsController?.let { ctrl ->
                    ctrl.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
                    ctrl.systemBarsBehavior =
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                }
            } else {
                @Suppress("DEPRECATION")
                window.decorView.systemUiVisibility = (
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                        View.SYSTEM_UI_FLAG_FULLSCREEN or
                        View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                        View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                        View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                        View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    )
            }
        } catch (_: Throwable) {
        }
    }
}
