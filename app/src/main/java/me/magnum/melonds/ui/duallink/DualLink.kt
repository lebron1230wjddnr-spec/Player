package me.magnum.melonds.ui.duallink

import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface

/**
 * 두 기기 연결 공통 부분 (핫스팟 또는 같은 Wi-Fi)
 *
 * 원리: 한 기기가 핫스팟을 켜면 그 기기가 작은 공유기가 됨 → 다른 기기가 접속하면 같은 네트워크
 *  → UDP 방송으로 상대를 찾고(못 찾으면 주소 직접 입력), TCP로 데이터를 주고받음.
 *  두 기기 사이에서만 오가므로 모바일 데이터를 쓰지 않음.
 */
object DualLink {
    const val SCREEN_TCP_PORT = 47800
    const val SCREEN_UDP_PORT = 47801
    const val SAVE_TCP_PORT = 47802
    const val SAVE_UDP_PORT = 47803

    const val SCREEN_HELLO = "MELONKO_SCREEN?"
    const val SAVE_HELLO = "MELONKO_SAVE?"
    const val REPLY = "MELONKO!"

    // 화면 연결 메시지 종류
    const val MSG_FRAME = 1      // 본체→받는쪽: [화면 1바이트][길이 4바이트][압축된 RGB565]
    const val MSG_KEYS = 2       // 받는쪽→본체: [버튼 비트 4바이트] (비트 번호 = DS 키 번호)
    const val MSG_TOUCH = 3      // 받는쪽→본체: [눌림 1바이트][x 2바이트][y 2바이트]
    const val MSG_WANT = 4       // 받는쪽→본체: [원하는 화면 1바이트: 0=위, 1=아래]

    const val WIDTH = 256
    const val HEIGHT = 192
    const val PIXELS = WIDTH * HEIGHT

    /** 이 기기의 Wi-Fi/핫스팟 주소들 (화면에 표시해서 직접 입력할 수 있게) */
    fun localAddresses(): List<String> = try {
        NetworkInterface.getNetworkInterfaces().toList()
            .filter { it.isUp && !it.isLoopback }
            .flatMap { it.inetAddresses.toList() }
            .filter { it.address.size == 4 }
            .mapNotNull { it.hostAddress }
    } catch (e: Exception) {
        emptyList()
    }

    private fun broadcastAddresses(): List<InetAddress> {
        val list = mutableListOf(InetAddress.getByName("255.255.255.255"))
        try {
            for (ni in NetworkInterface.getNetworkInterfaces().toList()) {
                if (!ni.isUp || ni.isLoopback) continue
                for (ia in ni.interfaceAddresses) ia.broadcast?.let { list += it }
            }
        } catch (_: Exception) {
        }
        return list
    }

    /** 상대 기기 찾기: hello를 방송하고 대답한 기기의 주소를 반환 (못 찾으면 null) */
    fun discover(hello: String, udpPort: Int, timeoutMs: Int = 4000): String? {
        try {
            DatagramSocket().use { sock ->
                sock.broadcast = true
                sock.soTimeout = 500
                val bytes = hello.toByteArray()
                val deadline = System.currentTimeMillis() + timeoutMs
                val buf = ByteArray(64)
                while (System.currentTimeMillis() < deadline) {
                    for (addr in broadcastAddresses()) {
                        try { sock.send(DatagramPacket(bytes, bytes.size, addr, udpPort)) } catch (_: Exception) {}
                    }
                    try {
                        val p = DatagramPacket(buf, buf.size)
                        sock.receive(p)
                        if (String(p.data, 0, p.length) == REPLY) return p.address.hostAddress
                    } catch (_: Exception) {
                    }
                }
            }
        } catch (_: Exception) {
        }
        return null
    }

    /** 찾기 요청에 대답하는 스레드. 반환된 소켓을 닫으면 멈춤 */
    fun startResponder(hello: String, udpPort: Int): DatagramSocket? = try {
        val s = DatagramSocket(null)
        s.reuseAddress = true
        s.bind(InetSocketAddress(udpPort))
        Thread({
            val buf = ByteArray(64)
            val reply = REPLY.toByteArray()
            try {
                while (!s.isClosed) {
                    val p = DatagramPacket(buf, buf.size)
                    s.receive(p)
                    if (String(p.data, 0, p.length) == hello) s.send(DatagramPacket(reply, reply.size, p.address, p.port))
                }
            } catch (_: Exception) {
            }
        }, "duallink-responder").apply { isDaemon = true; start() }
        s
    } catch (e: Exception) {
        null
    }

    /** ARGB → RGB565 (DS 화면은 원래 15비트 색이라 거의 손실 없음) */
    fun toRgb565(src: IntArray, offset: Int, dst: ByteArray) {
        for (i in 0 until PIXELS) {
            val c = src[offset + i]
            val v = ((c shr 8) and 0xF800) or ((c shr 5) and 0x07E0) or ((c shr 3) and 0x001F)
            dst[i * 2] = v.toByte()
            dst[i * 2 + 1] = (v shr 8).toByte()
        }
    }

    fun fromRgb565(src: ByteArray, dst: IntArray) {
        for (i in 0 until PIXELS) {
            val v = (src[i * 2].toInt() and 0xFF) or ((src[i * 2 + 1].toInt() and 0xFF) shl 8)
            val r = (v shr 11) and 0x1F
            val g = (v shr 5) and 0x3F
            val b = v and 0x1F
            dst[i] = (0xFF shl 24) or (((r shl 3) or (r shr 2)) shl 16) or (((g shl 2) or (g shr 4)) shl 8) or ((b shl 3) or (b shr 2))
        }
    }
}
