package com.example.ndsemu

import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.ServerSocket
import java.net.Socket
import java.util.zip.Deflater
import java.util.zip.Inflater

/**
 * 두 기기 연결 (핫스팟 또는 같은 Wi-Fi)
 *
 * 원리:
 *  1. 본체(게임을 돌리는 기기)가 TCP 서버를 열고 기다림
 *  2. 받는 기기가 UDP 방송으로 "본체 있나요?"를 외침 → 본체가 대답 → 주소를 알게 됨
 *     (핫스팟은 공유기와 같은 역할이라, 같은 Wi-Fi에 있을 때와 똑같이 동작)
 *  3. 본체 → 받는 기기: 고른 화면(위/아래)만 압축해서 계속 보냄 (바뀐 프레임만)
 *  4. 받는 기기 → 본체: 버튼·터치 입력
 *
 * 데이터 양: 화면 1장 = 256×192×2바이트(RGB565) ≈ 98KB → 압축하면 보통 5~30KB
 *  → 60fps여도 초당 0.3~2MB 정도. 두 기기 사이에서만 오가므로 모바일 데이터는 쓰지 않음.
 */
object Link {
    const val TCP_PORT = 47800
    const val UDP_PORT = 47801
    private const val HELLO = "NDSEMU?"
    private const val REPLY = "NDSEMU!"

    // 메시지 종류 (1바이트) + 내용
    const val MSG_FRAME = 1      // 본체→받는쪽: [화면 번호 1바이트][압축 길이 4바이트][압축된 RGB565]
    const val MSG_KEYS = 2       // 받는쪽→본체: [버튼 비트 4바이트]
    const val MSG_TOUCH = 3      // 받는쪽→본체: [눌림 1바이트][x 2바이트][y 2바이트]
    const val MSG_WANT = 4       // 받는쪽→본체: [원하는 화면 1바이트: 0=위, 1=아래]

    const val PIXELS = NativeCore.WIDTH * NativeCore.HEIGHT

    /** 이 기기의 Wi-Fi/핫스팟 주소들 (본체 화면에 표시, 직접 입력용) */
    fun localAddresses(): List<String> = try {
        NetworkInterface.getNetworkInterfaces().toList()
            .filter { it.isUp && !it.isLoopback }
            .flatMap { it.inetAddresses.toList() }
            .filter { it.address.size == 4 }
            .map { it.hostAddress ?: "" }
            .filter { it.isNotEmpty() }
    } catch (e: Exception) { emptyList() }

    /** 방송 주소 목록: 기본(255.255.255.255) + 각 네트워크의 방송 주소 (핫스팟은 이쪽이 필요한 경우가 많음) */
    private fun broadcastAddresses(): List<InetAddress> {
        val list = mutableListOf(InetAddress.getByName("255.255.255.255"))
        try {
            for (ni in NetworkInterface.getNetworkInterfaces()) {
                if (!ni.isUp || ni.isLoopback) continue
                for (ia in ni.interfaceAddresses) ia.broadcast?.let { list += it }
            }
        } catch (_: Exception) {}
        return list
    }

    /** 받는 기기: 본체를 찾아 주소 반환 (못 찾으면 null) */
    fun discover(timeoutMs: Int = 3000): String? {
        DatagramSocket().use { sock ->
            sock.broadcast = true
            sock.soTimeout = 500
            val hello = HELLO.toByteArray()
            val deadline = System.currentTimeMillis() + timeoutMs
            val buf = ByteArray(64)
            while (System.currentTimeMillis() < deadline) {
                for (addr in broadcastAddresses()) {
                    try { sock.send(DatagramPacket(hello, hello.size, addr, UDP_PORT)) } catch (_: Exception) {}
                }
                try {
                    val p = DatagramPacket(buf, buf.size)
                    sock.receive(p)
                    if (String(p.data, 0, p.length) == REPLY) return p.address.hostAddress
                } catch (_: Exception) {}
            }
        }
        return null
    }

    /** ARGB(32비트) → RGB565(16비트) 바이트. DS 화면은 원래 색이 15비트라 거의 손실 없음 */
    fun toRgb565(src: IntArray, dst: ByteArray) {
        for (i in 0 until PIXELS) {
            val c = src[i]
            val v = ((c shr 8) and 0xF800) or ((c shr 5) and 0x07E0) or ((c shr 3) and 0x001F)
            dst[i * 2] = v.toByte(); dst[i * 2 + 1] = (v shr 8).toByte()
        }
    }

    fun fromRgb565(src: ByteArray, dst: IntArray) {
        for (i in 0 until PIXELS) {
            val v = (src[i * 2].toInt() and 0xFF) or ((src[i * 2 + 1].toInt() and 0xFF) shl 8)
            val r = (v shr 11) and 0x1F; val g = (v shr 5) and 0x3F; val b = v and 0x1F
            dst[i] = (0xFF shl 24) or ((r shl 3 or (r shr 2)) shl 16) or ((g shl 2 or (g shr 4)) shl 8) or (b shl 3 or (b shr 2))
        }
    }
}

/**
 * 본체 쪽 서버. 게임 실행 스레드가 매 프레임 [offerFrame]을 부르면,
 * 연결된 기기가 원하는 화면이 바뀌었을 때만 압축해서 보냄.
 */
class LinkServer(
    private val onKeys: (Int) -> Unit,
    private val onTouch: (Boolean, Int, Int) -> Unit,
    private val onStatus: (String) -> Unit,
) {
    @Volatile private var running = false
    private var server: ServerSocket? = null
    private var udp: DatagramSocket? = null
    @Volatile private var out: DataOutputStream? = null
    @Volatile private var wantScreen = 1       // 기본: 받는 기기에 아래 화면 (터치용)
    private val sendLock = Object()
    private val raw = ByteArray(Link.PIXELS * 2)
    private val packed = ByteArray(Link.PIXELS * 2 + 1024)
    private val deflater = Deflater(1)          // 1 = 가장 빠른 압축 (지연 시간이 더 중요)
    private var lastSent: IntArray? = null
    private var frameCounter = 0

    val connected get() = out != null

    fun start() {
        if (running) return
        running = true
        // ① 찾기 요청에 대답하는 UDP
        Thread({
            try {
                DatagramSocket(null).use { s ->
                    s.reuseAddress = true
                    s.bind(InetSocketAddress(Link.UDP_PORT))
                    udp = s
                    val buf = ByteArray(64)
                    val reply = "NDSEMU!".toByteArray()
                    while (running) {
                        val p = DatagramPacket(buf, buf.size)
                        s.receive(p)
                        if (String(p.data, 0, p.length) == "NDSEMU?")
                            s.send(DatagramPacket(reply, reply.size, p.address, p.port))
                    }
                }
            } catch (_: Exception) {}
        }, "link-discovery").start()
        // ② 연결 받기 (한 번에 한 기기)
        Thread({
            try {
                ServerSocket(Link.TCP_PORT).use { ss ->
                    server = ss
                    onStatus("기기 연결 대기 중: " + Link.localAddresses().joinToString(", "))
                    while (running) {
                        val sock = ss.accept()
                        handleClient(sock)
                    }
                }
            } catch (e: Exception) {
                if (running) onStatus("연결 서버 오류: ${e.message}")
            }
        }, "link-server").start()
    }

    private fun handleClient(sock: Socket) {
        sock.tcpNoDelay = true
        val input = DataInputStream(BufferedInputStream(sock.getInputStream()))
        synchronized(sendLock) {
            out = DataOutputStream(BufferedOutputStream(sock.getOutputStream(), 64 * 1024))
            lastSent = null
        }
        onStatus("기기 연결됨: ${sock.inetAddress.hostAddress}")
        try {
            while (running) {
                when (input.readUnsignedByte()) {
                    Link.MSG_KEYS -> onKeys(input.readInt())
                    Link.MSG_TOUCH -> {
                        val down = input.readUnsignedByte() != 0
                        val x = input.readUnsignedShort(); val y = input.readUnsignedShort()
                        onTouch(down, x, y)
                    }
                    Link.MSG_WANT -> { wantScreen = input.readUnsignedByte() and 1; synchronized(sendLock) { lastSent = null } }
                    else -> throw IllegalStateException("알 수 없는 메시지")
                }
            }
        } catch (_: Exception) {
        } finally {
            synchronized(sendLock) { out = null }
            onKeys(0); onTouch(false, 0, 0)       // 끊기면 눌린 버튼이 계속 눌려 있지 않게
            try { sock.close() } catch (_: Exception) {}
            if (running) onStatus("기기 연결 끊김 — 다시 대기 중")
        }
    }

    /** 게임 스레드에서 매 프레임 호출. 연결이 없으면 아무 일도 안 함 */
    fun offerFrame(top: IntArray, bottom: IntArray) {
        val o = out ?: return
        val px = if (wantScreen == 0) top else bottom
        synchronized(sendLock) {
            // 바뀌지 않은 화면은 보내지 않음 (메뉴처럼 멈춘 화면은 데이터 0). 단 2초마다 한 번은 보냄
            val prev = lastSent
            frameCounter++
            if (prev != null && frameCounter % 120 != 0 && prev.contentEquals(px)) return
            lastSent = px.copyOf()
            Link.toRgb565(px, raw)
            deflater.reset()
            deflater.setInput(raw)
            deflater.finish()
            var n = 0
            while (!deflater.finished() && n < packed.size) n += deflater.deflate(packed, n, packed.size - n)
            try {
                o.writeByte(Link.MSG_FRAME)
                o.writeByte(wantScreen)
                o.writeInt(n)
                o.write(packed, 0, n)
                o.flush()
            } catch (_: Exception) {
                out = null
            }
        }
    }

    fun stop() {
        running = false
        try { server?.close() } catch (_: Exception) {}
        try { udp?.close() } catch (_: Exception) {}
        synchronized(sendLock) { try { out?.close() } catch (_: Exception) {}; out = null }
    }
}

/** 받는 기기 쪽. 본체가 보낸 화면을 [onFrame]으로 넘기고, 입력을 본체로 보냄 */
class LinkClient(
    private val onFrame: (screen: Int, pixels: IntArray) -> Unit,
    private val onStatus: (String) -> Unit,
) {
    @Volatile private var sock: Socket? = null
    @Volatile private var out: DataOutputStream? = null
    // 입력 메시지를 보내는 전용 스레드 1개 (순서 유지 + UI 스레드에서 네트워크 금지 규칙 지키기)
    private val sender = java.util.concurrent.Executors.newSingleThreadExecutor()

    /** host가 null이면 자동으로 찾음. 화면 번호 0=위, 1=아래 */
    fun connect(host: String?, screen: Int) {
        Thread({
            try {
                onStatus("본체 찾는 중…")
                val addr = host ?: Link.discover() ?: run {
                    onStatus("본체를 찾지 못했습니다. 본체 화면에 나온 주소를 직접 입력해 보세요"); return@Thread
                }
                onStatus("연결 중: $addr")
                val s = Socket()
                s.connect(InetSocketAddress(addr, Link.TCP_PORT), 4000)
                s.tcpNoDelay = true
                sock = s
                out = DataOutputStream(BufferedOutputStream(s.getOutputStream()))
                send { it.writeByte(Link.MSG_WANT); it.writeByte(screen) }
                onStatus("연결됨: $addr")
                val input = DataInputStream(BufferedInputStream(s.getInputStream(), 64 * 1024))
                val inflater = Inflater()
                val raw = ByteArray(Link.PIXELS * 2)
                var packed = ByteArray(64 * 1024)
                while (true) {
                    if (input.readUnsignedByte() != Link.MSG_FRAME) throw IllegalStateException("잘못된 데이터")
                    val which = input.readUnsignedByte()
                    val n = input.readInt()
                    if (n < 0 || n > raw.size + 1024) throw IllegalStateException("잘못된 길이")
                    if (packed.size < n) packed = ByteArray(n)
                    input.readFully(packed, 0, n)
                    inflater.reset()
                    inflater.setInput(packed, 0, n)
                    var got = 0
                    while (got < raw.size && !inflater.finished()) {
                        val k = inflater.inflate(raw, got, raw.size - got)
                        if (k == 0 && (inflater.needsInput() || inflater.needsDictionary())) break
                        got += k
                    }
                    val px = IntArray(Link.PIXELS)
                    Link.fromRgb565(raw, px)
                    onFrame(which, px)
                }
            } catch (e: Exception) {
                if (sock != null) onStatus("연결 끊김: ${e.message ?: ""}")
                else onStatus("연결 실패: ${e.message ?: ""}")
            } finally {
                close()
            }
        }, "link-client").start()
    }

    private fun send(block: (DataOutputStream) -> Unit) {
        val o = out ?: return
        sender.execute { try { block(o); o.flush() } catch (_: Exception) {} }
    }

    fun sendKeys(mask: Int) = send { it.writeByte(Link.MSG_KEYS); it.writeInt(mask) }
    fun sendTouch(down: Boolean, x: Int, y: Int) =
        send { it.writeByte(Link.MSG_TOUCH); it.writeByte(if (down) 1 else 0); it.writeShort(x); it.writeShort(y) }
    fun want(screen: Int) = send { it.writeByte(Link.MSG_WANT); it.writeByte(screen) }

    fun close() {
        try { sock?.close() } catch (_: Exception) {}
        sock = null; out = null
    }
}
