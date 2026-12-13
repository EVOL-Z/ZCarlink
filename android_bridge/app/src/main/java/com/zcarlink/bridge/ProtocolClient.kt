package com.zcarlink.bridge

import android.graphics.Bitmap
import java.io.ByteArrayOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.ShortBuffer
import kotlin.concurrent.thread

/**
 * CEBridge 协议客户端 (与 WinCE 6 端 cebridge_proto.c / media_render.c 字节级完全对齐)
 * 支持三种底层传输无缝复用同一套协议:
 *   1. Wi-Fi / USB 共享网络 (RNDIS) / ADB 端口转发 (TCP Socket)
 *   2. 原生 USB Accessory (AOA) 流 (FileInputStream / FileOutputStream)
 *   3. 经典蓝牙 SPP 流
 */
class ProtocolClient(
    private val onTouch: (action: Int, x: Int, y: Int) -> Unit,
    private val onKey: (keyCode: Int) -> Unit,
    private val onLog: (String) -> Unit,
    private val onDisconnected: (() -> Unit)? = null
) {
    companion object {
        const val MAGIC_CECL = 0x4C434543
        const val MSG_HELLO = 0x0001
        const val MSG_HELLO_ACK = 0x0002
        const val MSG_VIDEO_TILE_RLE = 0x0010
        const val MSG_VIDEO_MJPEG = 0x0012
        const val MSG_VIDEO_H264 = 0x0013
        const val MSG_TOUCH = 0x0030
        const val MSG_KEY = 0x0031
        const val MSG_HEARTBEAT = 0x0040
        const val MSG_ADB_SHELL = 0x0052
        const val FLAG_COMMIT_FRAME = 0x0001
        const val FLAG_HB_ACK = 0x0002

        /**
         * 主动探测 + 被动监听双模式发现 WinCE 6 车机:
         *   向所有活跃网卡（含 USB RNDIS 共享网络与 Wi-Fi）发送 ZCARLINK_PROBE，
         *   同时监听车机定期广播，实现 <0.5 秒极速发现。
         */
        fun discoverHeadUnits(
            port: Int = 52889,
            timeoutMs: Int = 2500,
            targetBroadcasts: List<String>? = null,
            onFound: (ip: String, info: String) -> Unit
        ) {
            thread(name = "ce-discover") {
                val foundIps = HashSet<String>()
                var sock: DatagramSocket? = null
                try {
                    // 优先绑定 52889 以接收车机主动广播；若端口被占用则退回随机端口主动探测
                    val s = try {
                        DatagramSocket(port)
                    } catch (_: Exception) {
                        DatagramSocket()
                    }
                    sock = s
                    s.broadcast = true
                    s.soTimeout = 400

                    val probeBytes = "ZCARLINK_PROBE".toByteArray()
                    val bcasts = targetBroadcasts ?: UsbTransportManager.getAllBroadcastAddresses()

                    val end = System.currentTimeMillis() + timeoutMs
                    var lastProbe = 0L
                    val buf = ByteArray(256)

                    while (System.currentTimeMillis() < end) {
                        val now = System.currentTimeMillis()
                        if (now - lastProbe >= 600L) {
                            lastProbe = now
                            for (bcastIp in bcasts) {
                                try {
                                    val pkt = DatagramPacket(
                                        probeBytes, probeBytes.size,
                                        InetAddress.getByName(bcastIp), port
                                    )
                                    s.send(pkt)
                                } catch (_: Exception) {
                                }
                            }
                        }

                        try {
                            val pkt = DatagramPacket(buf, buf.size)
                            s.receive(pkt)
                            val msg = String(pkt.data, 0, pkt.length)
                            val ip = pkt.address.hostAddress ?: ""
                            if (msg.startsWith("ZCARLINK|") && ip.isNotEmpty() && foundIps.add(ip)) {
                                onFound(ip, msg)
                            }
                        } catch (_: Exception) {
                            // 单次 receive 超时继续循环
                        }
                    }
                } catch (_: Exception) {
                } finally {
                    try { sock?.close() } catch (_: Exception) {}
                }
            }
        }
    }

    private var onCloseCallback: (() -> Unit)? = null
    private var outStream: DataOutputStream? = null
    private var inStream: DataInputStream? = null
    @Volatile var isConnected = false
        private set

    @Volatile var targetWidth = 800
        private set
    @Volatile var targetHeight = 480
        private set
    @Volatile var targetFps = 30
        private set
    @Volatile var headUnitCaps: Int = 0
        private set
    @Volatile var headUnitScreenW: Int = 800
        private set
    @Volatile var headUnitAvailRamMb: Int = 50
        private set
    @Volatile var headUnitDecodeMs: Int = 15
        private set
    @Volatile var headUnitFpsX10: Int = 0
        private set
    @Volatile var adaptiveJpegQ: Int = 90
        private set
    @Volatile var adaptiveRleBudgetBytes: Int = 128 * 1024
        private set
    val supportsAdbShell: Boolean
        get() = (headUnitCaps and 0x10) != 0
    val supportsMjpeg: Boolean
        get() = (headUnitCaps and 0x20) != 0
    val supportsTelemetry: Boolean
        get() = (headUnitCaps and 0x40) != 0
    val supportsHwH264: Boolean
        get() = (headUnitCaps and 0x80) != 0

    @Volatile var hwEncodeEnabled: Boolean = true
    private var h264Encoder: HwH264Encoder? = null

    private var prevFrame565: ShortArray? = null
    private val writeLock = Any()
    private val encodeLock = Any()
    @Volatile private var pendingTrim = false

    // 高刷零锁零 GC 复用缓冲: 彻底消除 ByteArrayOutputStream 逐字节 synchronized 锁开销
    private val tilePxScratch = ShortArray(64 * 64)
    private val tileRawBuf = ByteArray(64 * 64 * 2 + 128)
    private var frameRawBuf = ByteArray(512 * 1024)
    private val jpegBos = ByteArrayOutputStream(65536)
    private var jpegBmp: Bitmap? = null
    private var jpegBmpW = 0
    private var jpegBmpH = 0

    @Volatile var lastHeartbeatAckMs: Long = 0L
        private set
    @Volatile var heartbeatsAcked: Int = 0
        private set
    @Volatile private var userDisconnected = false
    @Volatile private var acceptServerSocket: ServerSocket? = null

    /**
     * USB ADB 反向监听模式 (适配无 Wi-Fi 纯 USB WinCE 6.0 车机):
     *   在手机本地 127.0.0.1:<port> 监听，车机通过 USB ADB1: 发送 OPEN "tcp:52888" 后，
     *   系统 adbd 自动把数据流转发到本端口，无需 Root / 无需 Wi-Fi / 兼容 Android 10~17。
     */
    fun acceptLoopback(
        port: Int = 52888,
        timeoutMs: Int = 120000,
        isStopping: () -> Boolean = { false },
        onWaiting: () -> Unit = {}
    ): Boolean {
        userDisconnected = false
        var server: ServerSocket? = null
        return try {
            val srv = ServerSocket()
            server = srv
            srv.reuseAddress = true
            srv.bind(InetSocketAddress(InetAddress.getByName("127.0.0.1"), port), 2)
            srv.soTimeout = 1000
            acceptServerSocket = srv
            onWaiting()

            val deadline = System.currentTimeMillis() + timeoutMs
            var accepted: Socket? = null
            while (!userDisconnected && !isStopping() && System.currentTimeMillis() < deadline) {
                try {
                    accepted = srv.accept()
                    break
                } catch (_: SocketTimeoutException) {
                    // 继续等待车机发起 ADB OPEN tcp:52888
                }
            }

            try { srv.close() } catch (_: Exception) {}
            acceptServerSocket = null
            server = null

            val s = accepted ?: return false
            s.tcpNoDelay = true
            s.keepAlive = true
            s.soTimeout = 45000
            // 16KB 紧致发送缓冲与 WinCE adb_driver.dll 16KB URB 精准对齐，彻底消除 TCP/USB 积压延迟
            s.sendBufferSize = 16384
            connectStream(
                input = s.getInputStream(),
                output = s.getOutputStream(),
                label = "USB ADB (127.0.0.1:$port)",
                onClose = { try { s.close() } catch (_: Exception) {} }
            )
        } catch (e: Exception) {
            onLog("USB ADB 监听异常: ${e.message}")
            disconnect()
            false
        } finally {
            try { server?.close() } catch (_: Exception) {}
            if (acceptServerSocket === server) acceptServerSocket = null
        }
    }

    /** 通过 TCP 连接 (Wi-Fi / USB RNDIS 共享网络 / ADB 转发) */
    fun connect(host: String, port: Int): Boolean {
        userDisconnected = false
        return try {
            val s = Socket()
            s.tcpNoDelay = true
            s.keepAlive = true
            s.soTimeout = 15000 // 15 秒无任何下行(含心跳ACK)判定死链
            s.sendBufferSize = 131072
            s.connect(InetSocketAddress(host, port), 4000)
            connectStream(
                input = s.getInputStream(),
                output = s.getOutputStream(),
                label = "TCP $host:$port",
                onClose = { try { s.close() } catch (_: Exception) {} }
            )
        } catch (e: Exception) {
            onLog("Connect failed: ${e.message}")
            disconnect()
            false
        }
    }

    /** 通过任意字节流连接 (原生 USB AOA 通道 / 蓝牙 SPP 通道) */
    fun connectStream(
        input: InputStream,
        output: OutputStream,
        label: String,
        onClose: () -> Unit
    ): Boolean {
        return try {
            inStream = DataInputStream(input)
            outStream = DataOutputStream(output)
            onCloseCallback = onClose
            isConnected = true

            // 发送 HELLO 握手
            sendPacket(MSG_HELLO, 0, ByteArray(0))
            startReaderLoop()
            onLog("Connected via $label")
            true
        } catch (e: Exception) {
            onLog("Stream handshake failed ($label): ${e.message}")
            disconnect()
            false
        }
    }

    fun resetPrevFrame() {
        prevFrame565 = null
    }

    /** 相机拍照/系统低内存时仅置位安全瘦身标志，由编码线程在帧边界释放，彻底杜绝跨线程 recycle Bitmap 崩溃断连 */
    fun trimMemory() {
        pendingTrim = true
    }

    private fun applyPendingTrimLocked() {
        if (!pendingTrim) return
        pendingTrim = false
        try { h264Encoder?.release() } catch (_: Throwable) {}
        h264Encoder = null
        try { jpegBmp?.recycle() } catch (_: Throwable) {}
        jpegBmp = null
        jpegBmpW = 0
        jpegBmpH = 0
        if (frameRawBuf.size > 512 * 1024) {
            frameRawBuf = ByteArray(512 * 1024)
        }
    }

    fun disconnect() {
        userDisconnected = true
        disconnectInternal(notifyCallback = false)
    }

    private fun disconnectInternal(notifyCallback: Boolean) {
        val wasConnected = isConnected
        isConnected = false
        pendingTrim = true
        prevFrame565 = null
        try { acceptServerSocket?.close() } catch (_: Throwable) {}
        acceptServerSocket = null
        try { onCloseCallback?.invoke() } catch (_: Throwable) {}
        onCloseCallback = null
        outStream = null
        inStream = null
        if (notifyCallback && wasConnected && !userDisconnected) {
            try { onDisconnected?.invoke() } catch (_: Throwable) {}
        }
    }

    private fun startReaderLoop() {
        thread(name = "ce-rx") {
            val hdr = ByteArray(12)
            try {
                val ins = inStream ?: return@thread
                while (isConnected) {
                    ins.readFully(hdr)
                    val bb = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN)
                    val magic = bb.int
                    val type = bb.short.toInt() and 0xFFFF
                    val flags = bb.short.toInt() and 0xFFFF
                    val len = bb.int
                    if (magic != MAGIC_CECL || len < 0 || len > 65536) break
                    val payload = ByteArray(len)
                    if (len > 0) ins.readFully(payload)
                    handleIncoming(type, flags, payload)
                }
            } catch (_: Throwable) {
            } finally {
                disconnectInternal(notifyCallback = true)
                onLog("Disconnected from head unit")
            }
        }
    }

    private fun handleIncoming(type: Int, flags: Int, payload: ByteArray) {
        val bb = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN)
        when (type) {
            MSG_HELLO_ACK -> if (payload.size >= 8) {
                bb.short // proto_ver
                targetWidth = bb.short.toInt() and 0xFFFF
                targetHeight = bb.short.toInt() and 0xFFFF
                targetFps = (bb.short.toInt() and 0xFFFF).coerceIn(15, 60)
                if (payload.size >= 12) {
                    headUnitCaps = bb.int
                }
                if (payload.size >= 20) {
                    bb.int // video_rx_cap
                    val sw = bb.short.toInt() and 0xFFFF
                    val ramMb = bb.short.toInt() and 0xFFFF
                    if (sw >= 320) headUnitScreenW = sw
                    if (ramMb > 0) headUnitAvailRamMb = ramMb
                }
                val pxCount = targetWidth * targetHeight
                if (headUnitAvailRamMb in 1..24 || pxCount > 450_000) {
                    adaptiveJpegQ = 86
                    adaptiveRleBudgetBytes = 96 * 1024
                } else {
                    adaptiveJpegQ = 90
                    adaptiveRleBudgetBytes = 128 * 1024
                }
                lastHeartbeatAckMs = System.currentTimeMillis()
                val hwTag = if (supportsHwH264) " · 车机H.264硬解就绪" else ""
                onLog("车机自适应握手: ${targetWidth}x${targetHeight}@${targetFps}fps · 内存${headUnitAvailRamMb}MB · Q$adaptiveJpegQ$hwTag")
            }
            MSG_TOUCH -> if (payload.size >= 6) {
                val action = bb.short.toInt() and 0xFFFF
                val x = bb.short.toInt() and 0xFFFF
                val y = bb.short.toInt() and 0xFFFF
                onTouch(action, x, y)
            }
            MSG_KEY -> if (payload.size >= 4) {
                onKey(bb.int)
            }
            MSG_HEARTBEAT -> {
                if ((flags and FLAG_HB_ACK) != 0) {
                    lastHeartbeatAckMs = System.currentTimeMillis()
                    heartbeatsAcked++
                    // 解析 WinCE 8 字节实时遥测，驱动闭环自适应画质、RLE 预算与动态帧率
                    if (payload.size >= 8) {
                        val decMs = bb.short.toInt() and 0xFFFF
                        val fps10 = bb.short.toInt() and 0xFFFF
                        val ramMb = bb.short.toInt() and 0xFFFF
                        val liveTargetFps = bb.short.toInt() and 0xFFFF
                        headUnitDecodeMs = decMs
                        headUnitFpsX10 = fps10
                        if (ramMb > 0) headUnitAvailRamMb = ramMb
                        if (liveTargetFps in 15..60) targetFps = liveTargetFps
                        updateAdaptiveProfile(decMs + lastFrameWriteMs.toInt())
                    }
                } else {
                    sendPacket(MSG_HEARTBEAT, FLAG_HB_ACK, ByteArray(0))
                }
            }
        }
    }

    private fun sendPacket(msgType: Int, flags: Int, payload: ByteArray) {
        synchronized(writeLock) {
            val out = outStream ?: return
            val hdr = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
                .putInt(MAGIC_CECL)
                .putShort(msgType.toShort())
                .putShort(flags.toShort())
                .putInt(payload.size)
                .array()
            out.write(hdr)
            if (payload.isNotEmpty()) out.write(payload)
            out.flush()
            lastTxMs = System.currentTimeMillis()
        }
    }

    /** 最近一次向车机发送任意数据的时间 (用于 USB ADB 空闲保活节拍) */
    @Volatile var lastTxMs: Long = 0L
        private set

    /** 最近一次发送真实视频帧的时间 (与空闲心跳彻底解耦，避免心跳饿死无损锐化!) */
    @Volatile var lastVideoFrameTxMs: Long = 0L
        private set

    /** 最近一帧实际写入底层通道的耗时 (用于动态节拍防积压，消除延迟) */
    @Volatile var lastFrameWriteMs: Long = 0L
        private set

    /** 最近一帧是否走 MJPEG 编码 (用于 WinCE 单核 ARM11 限频防饿死蓝牙驱动) */
    @Volatile var lastFrameWasMjpeg: Boolean = false
        private set

    /**
     * USB ADB 空闲节拍 (无需车机回复):
     *   车机端 SiRF adb_driver.dll 的读写共用一把内部锁、每次读最长阻塞 1 秒，
     *   画面静止时车机触控会因此最多延迟 1 秒。每 ~100ms 下发一个 12 字节带 ACK 标志的心跳，
     *   让车机读操作及时返回、释放驱动锁，触控回传延迟降至 ~100ms。车机对 ACK 心跳不回包。
     */
    fun sendIdlePing(): Boolean {
        if (!isConnected) return false
        return try {
            sendPacket(MSG_HEARTBEAT, FLAG_HB_ACK, ByteArray(0))
            true
        } catch (_: Exception) {
            false
        }
    }

    /** 通过车机已授权 USB ADB 隧道免 Root 执行 shell 命令 (用于独立屏投放 App 与免 Root 跨屏触控) */
    fun sendAdbShell(cmd: String): Boolean {
        if (!isConnected || !supportsAdbShell || cmd.isBlank()) return false
        return try {
            sendPacket(MSG_ADB_SHELL, 0, cmd.toByteArray(Charsets.UTF_8))
            true
        } catch (_: Exception) {
            false
        }
    }

    /** 主动发送心跳包并附带 6 字节手机电量/双卡信号状态 (同步至车机侧边栏左上角状态区，兼容旧 4 字节解析) */
    fun sendHeartbeat(
        battPct: Int = -1,
        charging: Boolean = false,
        sigBars: Int = 0,
        netType: Int = 0,
        sig2Bars: Int = -1,
        net2Type: Int = 0
    ): Boolean {
        if (!isConnected) return false
        return try {
            val payload = byteArrayOf(
                if (battPct in 0..100) battPct.toByte() else 0xFF.toByte(),
                if (charging) 1.toByte() else 0.toByte(),
                sigBars.coerceIn(0, 4).toByte(),
                netType.coerceIn(0, 3).toByte(),
                if (sig2Bars in 0..4) sig2Bars.toByte() else 0xFF.toByte(),
                net2Type.coerceIn(0, 3).toByte()
            )
            sendPacket(MSG_HEARTBEAT, 0, payload)
            true
        } catch (_: Exception) {
            false
        }
    }

    private fun ensureFrameBufCap(needed: Int) {
        if (frameRawBuf.size < needed) {
            frameRawBuf = frameRawBuf.copyOf(maxOf(needed, frameRawBuf.size * 2))
        }
    }

    private fun putU16Le(buf: ByteArray, pos: Int, v: Int): Int {
        buf[pos] = (v and 0xFF).toByte()
        buf[pos + 1] = ((v ushr 8) and 0xFF).toByte()
        return pos + 2
    }

    private fun putU32Le(buf: ByteArray, pos: Int, v: Int): Int {
        buf[pos] = (v and 0xFF).toByte()
        buf[pos + 1] = ((v ushr 8) and 0xFF).toByte()
        buf[pos + 2] = ((v ushr 16) and 0xFF).toByte()
        buf[pos + 3] = ((v ushr 24) and 0xFF).toByte()
        return pos + 4
    }

    private fun sendMjpegFrame(curr: ShortArray, w: Int, h: Int, quality: Int): Boolean {
        return try {
            if (jpegBmp == null || jpegBmp?.isRecycled == true || jpegBmpW != w || jpegBmpH != h) {
                try { jpegBmp?.recycle() } catch (_: Throwable) {}
                jpegBmp = Bitmap.createBitmap(w, h, Bitmap.Config.RGB_565)
                jpegBmpW = w
                jpegBmpH = h
            }
            val bmp = jpegBmp ?: return false
            bmp.copyPixelsFromBuffer(ShortBuffer.wrap(curr))
            jpegBos.reset()
            if (bmp.compress(Bitmap.CompressFormat.JPEG, quality, jpegBos) && jpegBos.size() > 0) {
                val jpgBytes = jpegBos.toByteArray()
                val jpgLen = jpgBytes.size
                ensureFrameBufCap(12 + jpgLen)
                var p = 0
                p = putU32Le(frameRawBuf, p, MAGIC_CECL)
                p = putU16Le(frameRawBuf, p, MSG_VIDEO_MJPEG)
                p = putU16Le(frameRawBuf, p, FLAG_COMMIT_FRAME)
                p = putU32Le(frameRawBuf, p, jpgLen)
                System.arraycopy(jpgBytes, 0, frameRawBuf, p, jpgLen)
                p += jpgLen
                synchronized(writeLock) {
                    val out = outStream ?: return false
                    val t0 = System.currentTimeMillis()
                    try {
                        out.write(frameRawBuf, 0, p)
                        out.flush()
                        val now = System.currentTimeMillis()
                        lastTxMs = now
                        lastVideoFrameTxMs = now
                        lastFrameWriteMs = now - t0
                        lastFrameWasMjpeg = true
                    } catch (_: Throwable) {
                        disconnectInternal(notifyCallback = true)
                        return false
                    }
                }
                if (prevFrame565 == null || prevFrame565!!.size != curr.size) {
                    prevFrame565 = curr.copyOf()
                } else {
                    System.arraycopy(curr, 0, prevFrame565!!, 0, curr.size)
                }
                true
            } else false
        } catch (_: Throwable) {
            false
        }
    }

    /** 闭环自适应画质与码率控制: 严守高清晰底线 (Q86~Q94)，绝不降为模糊低质 JPEG */
    private fun updateAdaptiveProfile(loopMs: Int) {
        when {
            loopMs <= 28 -> {
                adaptiveJpegQ = (adaptiveJpegQ + 2).coerceAtMost(94)
                adaptiveRleBudgetBytes = (adaptiveRleBudgetBytes + 12288).coerceAtMost(168 * 1024)
            }
            loopMs in 29..52 -> {
                if (adaptiveJpegQ < 90) adaptiveJpegQ++
                else if (adaptiveJpegQ > 92) adaptiveJpegQ--
                adaptiveRleBudgetBytes = adaptiveRleBudgetBytes.coerceIn(112 * 1024, 152 * 1024)
            }
            loopMs in 53..80 -> {
                adaptiveJpegQ = (adaptiveJpegQ - 2).coerceAtLeast(88)
                adaptiveRleBudgetBytes = (adaptiveRleBudgetBytes - 8192).coerceAtLeast(104 * 1024)
            }
            else -> {
                adaptiveJpegQ = (adaptiveJpegQ - 3).coerceAtLeast(86)
                adaptiveRleBudgetBytes = 96 * 1024
            }
        }
    }

    /**
     * 极致低延迟闭环自适应混合帧编码器 (v2.10.0):
     *   1. 局部变化 (<=24 脏块) 或 驾驶舱简洁画面 (RLE <= 动态预算): 100% 无损 Tile-RLE 毫秒直出
     *   2. 大面积复杂动态画面: 自适应 Q68~Q88 极速 MJPEG (丝滑高帧不卡手)
     *   3. 画面静止 220ms 后自动触发可中断分片 100% 无损 Tile-RLE 锐化，兼得丝滑帧率与原生点对点锐度!
     */
    fun sendFrameRgb565Delta(curr: ShortArray, w: Int, h: Int, preferLossless: Boolean = true) {
        if (!isConnected) return
        synchronized(encodeLock) {
            if (!isConnected) return
            applyPendingTrimLocked()
            sendFrameRgb565DeltaLocked(curr, w, h, preferLossless)
        }
    }

    private fun sendFrameRgb565DeltaLocked(curr: ShortArray, w: Int, h: Int, preferLossless: Boolean) {
        val prev = prevFrame565
        val tileSize = 64
        val dirtyTiles = ArrayList<IntArray>(32)

        var ty = 0
        while (ty < h) {
            val th = minOf(tileSize, h - ty)
            var tx = 0
            while (tx < w) {
                val tw = minOf(tileSize, w - tx)
                if (prev == null || prev.size != curr.size || isTileChanged(prev, curr, w, tx, ty, tw, th)) {
                    dirtyTiles.add(intArrayOf(tx, ty, tw, th))
                }
                tx += tileSize
            }
            ty += tileSize
        }

        if (dirtyTiles.isEmpty()) return

        val motionQ = adaptiveJpegQ.coerceIn(86, 94)
        val cockpitQ = (adaptiveJpegQ + 2).coerceIn(90, 94)

        // 第三方动态应用超大面积刷新 (>40 脏块，约 >42% 屏幕): 优先硬编 H.264，否则高质 Q86~Q94 MJPEG；
        // 中小面积变化 (<=40 脏块，如地图路名/歌词/导航栏刷新) 直接走 100% 无损 Tile-RLE 保持点对点清晰!
        if (!preferLossless && dirtyTiles.size > 40) {
            if (hwEncodeEnabled && supportsHwH264 && sendH264Frame(curr, w, h)) {
                if (lastFrameWriteMs > 55L) updateAdaptiveProfile(headUnitDecodeMs + lastFrameWriteMs.toInt())
                return
            }
            if (supportsMjpeg && sendMjpegFrame(curr, w, h, motionQ)) {
                if (lastFrameWriteMs > 55L) updateAdaptiveProfile(headUnitDecodeMs + lastFrameWriteMs.toInt())
                return
            }
        }

        // 零锁编码 Tile-RLE (若大面积驾驶舱画面超过自适应字节预算则切 Q90+ 秒显 + 120ms 后无损锐化)
        val rleByteBudget = if (supportsMjpeg && dirtyTiles.size > 36) adaptiveRleBudgetBytes else Int.MAX_VALUE
        var fp = 0
        var exceededBudget = false
        for (i in dirtyTiles.indices) {
            val t = dirtyTiles[i]
            val payloadLen = encodeTileRleFast(curr, w, t[0], t[1], t[2], t[3])
            if (fp + 12 + payloadLen > rleByteBudget) {
                exceededBudget = true
                break
            }
            ensureFrameBufCap(fp + 12 + payloadLen)
            val flags = if (i == dirtyTiles.lastIndex) FLAG_COMMIT_FRAME else 0
            fp = putU32Le(frameRawBuf, fp, MAGIC_CECL)
            fp = putU16Le(frameRawBuf, fp, MSG_VIDEO_TILE_RLE)
            fp = putU16Le(frameRawBuf, fp, flags)
            fp = putU32Le(frameRawBuf, fp, payloadLen)
            System.arraycopy(tileRawBuf, 0, frameRawBuf, fp, payloadLen)
            fp += payloadLen
        }

        if (exceededBudget) {
            if (hwEncodeEnabled && supportsHwH264 && sendH264Frame(curr, w, h)) return
            if (supportsMjpeg && sendMjpegFrame(curr, w, h, cockpitQ)) return
            // JPEG 异常时无预算限制重编 RLE 兜底
            fp = 0
            for (i in dirtyTiles.indices) {
                val t = dirtyTiles[i]
                val payloadLen = encodeTileRleFast(curr, w, t[0], t[1], t[2], t[3])
                ensureFrameBufCap(fp + 12 + payloadLen)
                val flags = if (i == dirtyTiles.lastIndex) FLAG_COMMIT_FRAME else 0
                fp = putU32Le(frameRawBuf, fp, MAGIC_CECL)
                fp = putU16Le(frameRawBuf, fp, MSG_VIDEO_TILE_RLE)
                fp = putU16Le(frameRawBuf, fp, flags)
                fp = putU32Le(frameRawBuf, fp, payloadLen)
                System.arraycopy(tileRawBuf, 0, frameRawBuf, fp, payloadLen)
                fp += payloadLen
            }
        }

        lastFrameWasMjpeg = false

        synchronized(writeLock) {
            val out = outStream ?: return
            val t0 = System.currentTimeMillis()
            try {
                out.write(frameRawBuf, 0, fp)
                out.flush()
                val now = System.currentTimeMillis()
                lastTxMs = now
                lastVideoFrameTxMs = now
                lastFrameWriteMs = now - t0
            } catch (_: Throwable) {
                disconnectInternal(notifyCallback = true)
                return
            }
        }

        if (prevFrame565 == null || prevFrame565!!.size != curr.size) {
            prevFrame565 = curr.copyOf()
        } else {
            System.arraycopy(curr, 0, prevFrame565!!, 0, curr.size)
        }
    }

    /**
     * 可中断分片 100% 无损 Tile-RLE 锐化:
     *   每次仅发送 2 行瓦片 (约 24 块)，用户一碰屏幕或画面一动立刻中断让路，绝不引起触控卡顿!
     */
    fun sendLosslessSharpenPass(curr: ShortArray, w: Int, h: Int, shouldAbort: () -> Boolean = { false }) {
        if (!isConnected || !lastFrameWasMjpeg) return
        synchronized(encodeLock) {
            if (!isConnected || !lastFrameWasMjpeg) return
            applyPendingTrimLocked()
            val tileSize = 64
            var ty = 0
            while (ty < h) {
                if (!isConnected || shouldAbort()) return
                var fp = 0
                val bandEndY = minOf(h, ty + tileSize * 2)
                var rowY = ty
                while (rowY < bandEndY) {
                    val th = minOf(tileSize, h - rowY)
                    var tx = 0
                    while (tx < w) {
                        val tw = minOf(tileSize, w - tx)
                        val isBandLast = (rowY + tileSize >= bandEndY) && (tx + tileSize >= w)
                        val payloadLen = encodeTileRleFast(curr, w, tx, rowY, tw, th)
                        ensureFrameBufCap(fp + 12 + payloadLen)
                        fp = putU32Le(frameRawBuf, fp, MAGIC_CECL)
                        fp = putU16Le(frameRawBuf, fp, MSG_VIDEO_TILE_RLE)
                        fp = putU16Le(frameRawBuf, fp, if (isBandLast) FLAG_COMMIT_FRAME else 0)
                        fp = putU32Le(frameRawBuf, fp, payloadLen)
                        System.arraycopy(tileRawBuf, 0, frameRawBuf, fp, payloadLen)
                        fp += payloadLen
                        tx += tileSize
                    }
                    rowY += tileSize
                }
                if (shouldAbort()) return
                synchronized(writeLock) {
                    val out = outStream ?: return
                    val t0 = System.currentTimeMillis()
                    try {
                        out.write(frameRawBuf, 0, fp)
                        out.flush()
                        val now = System.currentTimeMillis()
                        lastTxMs = now
                        lastFrameWriteMs = now - t0
                    } catch (_: Throwable) {
                        disconnectInternal(notifyCallback = true)
                        return
                    }
                }
                ty = bandEndY
            }
            lastFrameWasMjpeg = false
        }
    }

    private fun sendH264Frame(curr: ShortArray, w: Int, h: Int): Boolean {
        if (!isConnected) return false
        val enc = h264Encoder ?: HwH264Encoder().also { h264Encoder = it }
        if (enc.failedPermanently) return false
        val nalu = enc.encodeRgb565(curr, w, h, targetFps) ?: return false
        val total = 12 + nalu.size
        ensureFrameBufCap(total)
        var fp = 0
        fp = putU32Le(frameRawBuf, fp, MAGIC_CECL)
        fp = putU16Le(frameRawBuf, fp, MSG_VIDEO_H264)
        fp = putU16Le(frameRawBuf, fp, FLAG_COMMIT_FRAME)
        fp = putU32Le(frameRawBuf, fp, nalu.size)
        System.arraycopy(nalu, 0, frameRawBuf, fp, nalu.size)
        fp += nalu.size

        synchronized(writeLock) {
            val out = outStream ?: return false
            val t0 = System.currentTimeMillis()
            try {
                out.write(frameRawBuf, 0, fp)
                out.flush()
                val now = System.currentTimeMillis()
                lastTxMs = now
                lastVideoFrameTxMs = now
                lastFrameWriteMs = now - t0
                lastFrameWasMjpeg = true
            } catch (_: Throwable) {
                disconnectInternal(notifyCallback = true)
                return false
            }
        }
        if (prevFrame565 == null || prevFrame565!!.size != curr.size) {
            prevFrame565 = curr.copyOf()
        } else {
            System.arraycopy(curr, 0, prevFrame565!!, 0, curr.size)
        }
        return true
    }

    private fun isTileChanged(prev: ShortArray, curr: ShortArray, stride: Int,
                              tx: Int, ty: Int, tw: Int, th: Int): Boolean {
        for (y in ty until ty + th) {
            val rowOff = y * stride + tx
            for (x in 0 until tw) {
                if (prev[rowOff + x] != curr[rowOff + x]) {
                    return true
                }
            }
        }
        return false
    }

    /** 零锁零分配高速 RLE 编码，直接写入预分配 tileRawBuf 并返回字节数 */
    private fun encodeTileRleFast(frame: ShortArray, stride: Int,
                                  tx: Int, ty: Int, tw: Int, th: Int): Int {
        val total = tw * th
        val tilePx = tilePxScratch
        var idx = 0
        for (y in ty until ty + th) {
            System.arraycopy(frame, y * stride + tx, tilePx, idx, tw)
            idx += tw
        }

        val dst = tileRawBuf
        var p = 0
        p = putU16Le(dst, p, tx)
        p = putU16Le(dst, p, ty)
        p = putU16Le(dst, p, tw)
        p = putU16Le(dst, p, th)

        var i = 0
        while (i < total) {
            var runLen = 1
            val firstPx = tilePx[i]
            while (i + runLen < total && runLen < 128 && tilePx[i + runLen] == firstPx) {
                runLen++
            }
            if (runLen >= 3) {
                dst[p++] = (0x80 or (runLen - 1)).toByte()
                val c = firstPx.toInt()
                dst[p++] = (c and 0xFF).toByte()
                dst[p++] = ((c ushr 8) and 0xFF).toByte()
                i += runLen
            } else {
                val start = i
                var litLen = 0
                while (i < total && litLen < 128) {
                    if (i + 2 < total && tilePx[i] == tilePx[i + 1] && tilePx[i] == tilePx[i + 2]) {
                        break
                    }
                    i++
                    litLen++
                }
                dst[p++] = (litLen - 1).toByte()
                for (k in start until start + litLen) {
                    val c = tilePx[k].toInt()
                    dst[p++] = (c and 0xFF).toByte()
                    dst[p++] = ((c ushr 8) and 0xFF).toByte()
                }
            }
        }
        return p
    }
}
