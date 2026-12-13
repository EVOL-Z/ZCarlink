package com.zcarlink.bridge

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Bundle
import java.io.ByteArrayOutputStream

/**
 * Android 10~17 硬件 H.264 (AVC Baseline) 低延迟视频编码器
 * Author: EVOLZ
 *
 * - 优先选用手机芯片硬件 MediaCodec (video/avc)，严格采用 Baseline Profile（无 B 帧重排）
 *   以最大程度兼容各类 WinCE 6.0 DMO / DirectShow / VPU 硬件 H.264 解码器。
 * - 自动缓存 SPS+PPS 并在每个关键帧 (IDR) 前自动拼接 Annex-B (00 00 00 01) 头。
 * - 预分配零 GC 复用 YUV 缓冲，异常时安全降级回 MJPEG/Tile-RLE。
 */
class HwH264Encoder {
    private var codec: MediaCodec? = null
    private var encW = 0
    private var encH = 0
    private var isSemiPlanar = true
    private var yuvBuf = ByteArray(0)
    private var spsPps: ByteArray? = null
    private var frameIndex = 0L
    private val outBos = ByteArrayOutputStream(65536)
    private val bufInfo = MediaCodec.BufferInfo()
    @Volatile var failedPermanently = false
        private set

    fun encodeRgb565(rgb565: ShortArray, w: Int, h: Int, fps: Int = 30): ByteArray? {
        if (failedPermanently || w < 64 || h < 64) return null
        val targetW = w and 1.inv()
        val targetH = h and 1.inv()
        if (codec == null || encW != targetW || encH != targetH) {
            if (!initCodec(targetW, targetH, fps)) {
                failedPermanently = true
                return null
            }
        }
        val mc = codec ?: return null

        return try {
            val inIdx = mc.dequeueInputBuffer(8_000L)
            if (inIdx >= 0) {
                val inBuf = mc.getInputBuffer(inIdx)
                if (inBuf != null) {
                    convertRgb565ToYuv420(rgb565, w, targetW, targetH, yuvBuf, isSemiPlanar)
                    inBuf.clear()
                    val copyLen = minOf(inBuf.capacity(), yuvBuf.size)
                    inBuf.put(yuvBuf, 0, copyLen)
                    val ptsUs = frameIndex * (1_000_000L / fps.coerceIn(15, 60))
                    frameIndex++
                    mc.queueInputBuffer(inIdx, 0, copyLen, ptsUs, 0)
                }
            }

            outBos.reset()
            var produced = false
            var loops = 0
            while (loops < 6) {
                loops++
                val outIdx = mc.dequeueOutputBuffer(bufInfo, if (produced) 0L else 12_000L)
                if (outIdx == MediaCodec.INFO_TRY_AGAIN_LATER) {
                    break
                } else if (outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    val fmt = mc.outputFormat
                    val csd0 = fmt.getByteBuffer("csd-0")
                    val csd1 = fmt.getByteBuffer("csd-1")
                    if (csd0 != null) {
                        val b0 = ByteArray(csd0.remaining())
                        csd0.duplicate().get(b0)
                        if (csd1 != null) {
                            val b1 = ByteArray(csd1.remaining())
                            csd1.duplicate().get(b1)
                            spsPps = b0 + b1
                        } else {
                            spsPps = b0
                        }
                    }
                } else if (outIdx >= 0) {
                    val outBuf = mc.getOutputBuffer(outIdx)
                    val sz = bufInfo.size
                    if (outBuf != null && sz > 0) {
                        outBuf.position(bufInfo.offset)
                        outBuf.limit(bufInfo.offset + sz)
                        val chunk = ByteArray(sz)
                        outBuf.get(chunk)

                        if ((bufInfo.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                            spsPps = chunk
                        } else {
                            val isKey = (bufInfo.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
                            if (isKey) {
                                val cfg = spsPps
                                if (cfg != null && !startsWithSps(chunk)) {
                                    outBos.write(cfg)
                                }
                            }
                            outBos.write(chunk)
                            produced = true
                        }
                    }
                    mc.releaseOutputBuffer(outIdx, false)
                    if (produced) break
                }
            }
            if (produced && outBos.size() > 0) outBos.toByteArray() else null
        } catch (_: Throwable) {
            release()
            failedPermanently = true
            null
        }
    }

    fun requestSyncFrame() {
        try {
            val b = Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) }
            codec?.setParameters(b)
        } catch (_: Throwable) {
        }
    }

    fun release() {
        try { codec?.stop() } catch (_: Throwable) {}
        try { codec?.release() } catch (_: Throwable) {}
        codec = null
        spsPps = null
        encW = 0
        encH = 0
        frameIndex = 0L
    }

    private fun initCodec(w: Int, h: Int, fps: Int): Boolean {
        release()
        return try {
            val picked = pickAvcEncoder() ?: return false
            val colorFmt = picked.second
            isSemiPlanar = (colorFmt == MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar)

            val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, w, h).apply {
                setInteger(MediaFormat.KEY_COLOR_FORMAT, colorFmt)
                setInteger(MediaFormat.KEY_BIT_RATE, 3_200_000)
                setInteger(MediaFormat.KEY_FRAME_RATE, fps.coerceIn(15, 60))
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
                setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
                setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
                setInteger(MediaFormat.KEY_LEVEL, MediaCodecInfo.CodecProfileLevel.AVCLevel31)
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                }
            }

            val mc = MediaCodec.createByCodecName(picked.first)
            try {
                mc.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            } catch (_: Throwable) {
                // 部分机型不支持显式 Baseline+Level，去掉 profile/level 约束重试
                val fallbackFmt = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, w, h).apply {
                    setInteger(MediaFormat.KEY_COLOR_FORMAT, colorFmt)
                    setInteger(MediaFormat.KEY_BIT_RATE, 3_200_000)
                    setInteger(MediaFormat.KEY_FRAME_RATE, fps.coerceIn(15, 60))
                    setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
                }
                mc.configure(fallbackFmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            }
            mc.start()
            codec = mc
            encW = w
            encH = h
            val needed = w * h * 3 / 2
            if (yuvBuf.size < needed) yuvBuf = ByteArray(needed)
            frameIndex = 0L
            true
        } catch (_: Throwable) {
            release()
            false
        }
    }

    private fun pickAvcEncoder(): Pair<String, Int>? {
        val list = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
        var swFallback: Pair<String, Int>? = null
        for (info in list) {
            if (!info.isEncoder) continue
            if (!info.supportedTypes.any { it.equals(MediaFormat.MIMETYPE_VIDEO_AVC, ignoreCase = true) }) continue
            val caps = try { info.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC) } catch (_: Throwable) { continue }
            val fmts = caps.colorFormats
            val color = when {
                fmts.contains(MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar) ->
                    MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar
                fmts.contains(MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Planar) ->
                    MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Planar
                else -> continue
            }
            val isHw = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                info.isHardwareAccelerated
            } else {
                !info.name.startsWith("OMX.google.", ignoreCase = true)
            }
            if (isHw) return Pair(info.name, color)
            if (swFallback == null) swFallback = Pair(info.name, color)
        }
        return swFallback
    }

    private fun startsWithSps(buf: ByteArray): Boolean {
        if (buf.size < 5) return false
        return buf[0].toInt() == 0 && buf[1].toInt() == 0 && buf[2].toInt() == 0 &&
            buf[3].toInt() == 1 && (buf[4].toInt() and 0x1F) == 7
    }

    private fun convertRgb565ToYuv420(
        src: ShortArray, srcStride: Int, w: Int, h: Int, dst: ByteArray, semiPlanar: Boolean
    ) {
        val frameSize = w * h
        val quarter = frameSize ushr 2
        var yPos = 0
        var uvPos = frameSize
        var uPos = frameSize
        var vPos = frameSize + quarter

        for (y in 0 until h) {
            val rowOff = y * srcStride
            val doUv = (y and 1) == 0
            for (x in 0 until w) {
                val p = src[rowOff + x].toInt() and 0xFFFF
                val r = ((p ushr 11) and 0x1F) shl 3
                val g = ((p ushr 5) and 0x3F) shl 2
                val b = (p and 0x1F) shl 3

                val yVal = ((66 * r + 129 * g + 25 * b + 128) shr 8) + 16
                dst[yPos++] = yVal.coerceIn(0, 255).toByte()

                if (doUv && (x and 1) == 0) {
                    val uVal = ((-38 * r - 74 * g + 112 * b + 128) shr 8) + 128
                    val vVal = ((112 * r - 94 * g - 18 * b + 128) shr 8) + 128
                    if (semiPlanar) {
                        dst[uvPos++] = uVal.coerceIn(0, 255).toByte()
                        dst[uvPos++] = vVal.coerceIn(0, 255).toByte()
                    } else {
                        dst[uPos++] = uVal.coerceIn(0, 255).toByte()
                        dst[vPos++] = vVal.coerceIn(0, 255).toByte()
                    }
                }
            }
        }
    }
}
