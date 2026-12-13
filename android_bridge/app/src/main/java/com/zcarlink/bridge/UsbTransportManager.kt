package com.zcarlink.bridge

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.ParcelFileDescriptor
import java.io.FileInputStream
import java.io.FileOutputStream
import java.net.Inet4Address
import java.net.NetworkInterface

/**
 * USB 传输与状态识别管理器:
 *   1. 原生 USB Accessory (AOA) 配件检测、权限申请与流打开
 *   2. USB 网络共享 (RNDIS / NCM) 网卡自动识别与子网广播地址提取
 */
object UsbTransportManager {

    const val ACTION_USB_PERMISSION = "com.zcarlink.bridge.USB_PERMISSION"

    data class UsbNetInfo(
        val interfaceName: String,
        val localIp: String,
        val broadcastIp: String
    )

    data class AoaConnection(
        val pfd: ParcelFileDescriptor,
        val input: FileInputStream,
        val output: FileOutputStream,
        val accessoryName: String
    ) {
        fun close() {
            try { input.close() } catch (_: Exception) {}
            try { output.close() } catch (_: Exception) {}
            try { pfd.close() } catch (_: Exception) {}
        }
    }

    /** 获取当前已连接的 USB AOA 车机配件（优先匹配 ZCarlink，否则返回首个配件） */
    fun findConnectedAccessory(context: Context): UsbAccessory? {
        val mgr = context.getSystemService(Context.USB_SERVICE) as? UsbManager ?: return null
        val list = mgr.accessoryList ?: return null
        if (list.isEmpty()) return null
        return list.firstOrNull {
            it.manufacturer.contains("ZCarlink", ignoreCase = true) ||
                it.manufacturer.contains("Baidu", ignoreCase = true) ||
                it.model.contains("WinCE", ignoreCase = true) ||
                it.model.contains("CarLife", ignoreCase = true)
        } ?: list[0]
    }

    fun hasAccessoryPermission(context: Context, accessory: UsbAccessory): Boolean {
        val mgr = context.getSystemService(Context.USB_SERVICE) as? UsbManager ?: return false
        return mgr.hasPermission(accessory)
    }

    fun requestAccessoryPermission(context: Context, accessory: UsbAccessory) {
        val mgr = context.getSystemService(Context.USB_SERVICE) as? UsbManager ?: return
        // Android 14+ (API 34+) 要求可变 PendingIntent 必须使用显式 Intent (setPackage)
        val intent = Intent(ACTION_USB_PERMISSION).setPackage(context.packageName)
        val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE
        } else {
            PendingIntent.FLAG_UPDATE_CURRENT
        }
        val pi = PendingIntent.getBroadcast(context, 0, intent, flags)
        mgr.requestPermission(accessory, pi)
    }

    fun openAccessory(context: Context, accessory: UsbAccessory): AoaConnection? {
        val mgr = context.getSystemService(Context.USB_SERVICE) as? UsbManager ?: return null
        if (!mgr.hasPermission(accessory)) return null
        val pfd = mgr.openAccessory(accessory) ?: return null
        val fd = pfd.fileDescriptor
        val name = "${accessory.manufacturer} ${accessory.model}".trim()
        return AoaConnection(
            pfd = pfd,
            input = FileInputStream(fd),
            output = FileOutputStream(fd),
            accessoryName = name
        )
    }

    /** 检测手机是否已启用 USB 网络共享 (rndis0 / usb0 / ncm0) 并返回本机 IP 与广播地址 */
    fun findUsbTetheringNetwork(): UsbNetInfo? {
        try {
            val ifaces = NetworkInterface.getNetworkInterfaces() ?: return null
            while (ifaces.hasMoreElements()) {
                val nif = ifaces.nextElement()
                if (!nif.isUp || nif.isLoopback) continue
                val name = nif.name.lowercase()
                if (name.startsWith("rndis") || name.startsWith("usb") || name.startsWith("ncm")) {
                    for (ia in nif.interfaceAddresses) {
                        val addr = ia.address
                        if (addr is Inet4Address && !addr.isLoopbackAddress) {
                            val localIp = addr.hostAddress ?: continue
                            val bcast = ia.broadcast?.hostAddress ?: guessBroadcast(localIp)
                            return UsbNetInfo(nif.name, localIp, bcast)
                        }
                    }
                }
            }
        } catch (_: Exception) {
        }
        return null
    }

    /** 枚举所有活跃非回环 IPv4 接口的广播地址 (含 Wi-Fi 与 USB 共享网络) */
    fun getAllBroadcastAddresses(): List<String> {
        val result = LinkedHashSet<String>()
        try {
            val ifaces = NetworkInterface.getNetworkInterfaces()
            while (ifaces != null && ifaces.hasMoreElements()) {
                val nif = ifaces.nextElement()
                if (!nif.isUp || nif.isLoopback) continue
                for (ia in nif.interfaceAddresses) {
                    val addr = ia.address
                    if (addr is Inet4Address && !addr.isLoopbackAddress) {
                        ia.broadcast?.hostAddress?.let { result.add(it) }
                    }
                }
            }
        } catch (_: Exception) {
        }
        result.add("255.255.255.255")
        return result.toList()
    }

    private fun guessBroadcast(ip: String): String {
        val parts = ip.split(".")
        return if (parts.size == 4) "${parts[0]}.${parts[1]}.${parts[2]}.255" else "255.255.255.255"
    }
}
