package com.zcarlink.bridge

import java.io.OutputStreamWriter

/**
 * 轻量常驻 su 通道 (仅在已 Root 手机上按需启用，未 Root 手机自动静默跳过):
 *   - 解决 MIUI/HyperOS 无障碍拦截或独立虚拟屏跨进程触控问题
 *   - 复用单个常驻 su 进程，避免每次触控 fork 新进程导致高延迟
 */
object RootInputHelper {
    private val lock = Any()
    private var proc: Process? = null
    private var writer: OutputStreamWriter? = null
    @Volatile private var rootUnavailable = false

    private fun ensureShellLocked(): OutputStreamWriter? {
        if (rootUnavailable) return null
        val p = proc
        if (p != null && writer != null) {
            try {
                p.exitValue()
                // 进程已退出，重建
                proc = null
                writer = null
            } catch (_: IllegalThreadStateException) {
                return writer
            }
        }
        return try {
            val np = ProcessBuilder("su").redirectErrorStream(true).start()
            val w = OutputStreamWriter(np.outputStream)
            proc = np
            writer = w
            w
        } catch (_: Throwable) {
            rootUnavailable = true
            null
        }
    }

    fun exec(cmd: String): Boolean {
        synchronized(lock) {
            val w = ensureShellLocked() ?: return false
            return try {
                w.write(cmd)
                w.write("\n")
                w.flush()
                true
            } catch (_: Throwable) {
                closeLocked()
                false
            }
        }
    }

    fun tap(displayId: Int, x: Int, y: Int): Boolean {
        val cmd = if (displayId > 0) "input -d $displayId tap $x $y" else "input tap $x $y"
        return exec(cmd)
    }

    fun swipe(displayId: Int, x1: Int, y1: Int, x2: Int, y2: Int, durMs: Long): Boolean {
        val d = durMs.coerceIn(40L, 500L)
        val cmd = if (displayId > 0) {
            "input -d $displayId swipe $x1 $y1 $x2 $y2 $d"
        } else {
            "input swipe $x1 $y1 $x2 $y2 $d"
        }
        return exec(cmd)
    }

    fun keyEvent(displayId: Int, keyCode: Int): Boolean {
        val cmd = if (displayId > 0) "input -d $displayId keyevent $keyCode" else "input keyevent $keyCode"
        return exec(cmd)
    }

    fun close() {
        synchronized(lock) { closeLocked() }
    }

    private fun closeLocked() {
        try { writer?.close() } catch (_: Throwable) {}
        try { proc?.destroy() } catch (_: Throwable) {}
        writer = null
        proc = null
    }
}
