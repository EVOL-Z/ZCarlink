package com.zcarlink.bridge

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.content.Context
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID
import kotlin.concurrent.thread

/**
 * 经典蓝牙 SPP/RFCOMM 辅助器 (安全防崩溃版):
 *   连接 WinCE 6 车机蓝牙后，通过 CEBridge WIFI_HANDOFF 消息获取车机端口与分辨率。
 */
object BluetoothDiscoveryHelper {
    private val SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")
    private const val MSG_WIFI_HANDOFF = 0x0050

    @SuppressLint("MissingPermission")
    fun handshakeWithHeadUnit(context: Context, device: BluetoothDevice, onResult: (String) -> Unit) {
        thread(name = "zcar-bt-handoff") {
            try {
                val bm = context.applicationContext.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
                try { bm?.adapter?.cancelDiscovery() } catch (_: Throwable) {}
                val sock = device.createRfcommSocketToServiceRecord(SPP_UUID)
                sock.connect()
                val out = sock.outputStream
                val ins = sock.inputStream

                val req = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
                    .putInt(ProtocolClient.MAGIC_CECL)
                    .putShort(MSG_WIFI_HANDOFF.toShort())
                    .putShort(0)
                    .putInt(0)
                    .array()
                out.write(req)
                out.flush()

                val hdr = ByteArray(12)
                if (ins.read(hdr) == 12) {
                    val bb = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN)
                    bb.int; bb.short; bb.short
                    val len = bb.int
                    if (len in 1..256) {
                        val body = ByteArray(len)
                        ins.read(body)
                        onResult(String(body))
                    }
                }
                sock.close()
            } catch (t: Throwable) {
                onResult("BT Handoff error: ${t.message}")
            }
        }
    }
}
