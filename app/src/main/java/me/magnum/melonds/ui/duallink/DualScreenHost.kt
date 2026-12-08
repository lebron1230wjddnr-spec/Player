package me.magnum.melonds.ui.duallink

import me.magnum.melonds.MelonEmulator
import me.magnum.melonds.domain.model.Input
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.DatagramSocket
import java.net.ServerSocket
import java.net.Socket
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.Deflater

/**
 * 본체(게임을 돌리는 기기) 쪽: 다른 기기에 DS 화면 하나를 보내고, 그 기기의 터치·버튼을 받아 게임에 넣음.
 *
 * 화면 얻는 방법: 에뮬레이터의 스크린샷 기능(takeScreenshot)을 매 프레임 사용
 *  → 다음 프레임이 그려질 때까지 기다렸다가 두 화면(256×384)을 버퍼에 복사해 줌
 *  → 받는 기기가 원하는 화면(위/아래) 절반만 압축해서 전송 (바뀐 프레임만)
 */
object DualScreenHost {
    @Volatile var running = false
        private set
    @Volatile var connectedPeer: String? = null
        private set

    private var server: ServerSocket? = null
    private var responder: DatagramSocket? = null
    @Volatile private var clientSocket: Socket? = null
    @Volatile private var wantScreen = 1          // 받는 기기가 고른 화면 (기본: 아래 화면, 터치용)

    // 본체에서 고르는 '보낼 화면'
    const val MODE_CLIENT = -1   // 받는 기기가 고름
    const val MODE_TOP = 0       // 화면 1 (위)
    const val MODE_BOTTOM = 1    // 화면 2 (아래)
    const val MODE_BOTH = 2      // 두 화면 모두 (받는 기기에 위아래로)
    const val MODE_AUTO = 3      // 자동: 고른 화면이 계속 비어 있으면(한 화면만 쓰는 게임) 다른 화면을 보냄
    @Volatile var screenMode = MODE_CLIENT
        set(value) { field = value; forceResend = true }
    @Volatile private var forceResend = false
    private var remoteKeys = 0
    var onStatusChanged: ((String) -> Unit)? = null

    fun modeLabel(mode: Int) = when (mode) {
        MODE_TOP -> "화면 1 (위)"
        MODE_BOTTOM -> "화면 2 (아래)"
        MODE_BOTH -> "두 화면 모두"
        MODE_AUTO -> "자동 (한 화면만 쓰는 게임용)"
        else -> "받는 기기가 선택"
    }

    fun statusText(): String = "보낼 화면: ${modeLabel(screenMode)}\n" + when {
        !running -> "꺼짐"
        connectedPeer != null -> "연결됨: $connectedPeer"
        else -> "연결 기다리는 중 — 이 기기 주소: " + DualLink.localAddresses().joinToString(", ").ifEmpty { "(Wi-Fi/핫스팟 없음)" }
    }

    private fun notifyStatus() { onStatusChanged?.invoke(statusText()) }

    /** frameBuffer: 에뮬레이터 스크린샷 버퍼 (256×384, 픽셀당 4바이트) */
    fun start(frameBuffer: ByteBuffer) {
        if (running) return
        running = true
        responder = DualLink.startResponder(DualLink.SCREEN_HELLO, DualLink.SCREEN_UDP_PORT)
        Thread({
            try {
                ServerSocket(DualLink.SCREEN_TCP_PORT).use { ss ->
                    server = ss
                    notifyStatus()
                    while (running) {
                        val sock = ss.accept()
                        clientSocket?.let { try { it.close() } catch (_: Exception) {} }   // 한 번에 한 기기
                        handleClient(sock, frameBuffer)
                    }
                }
            } catch (_: Exception) {
            }
        }, "duallink-server").apply { isDaemon = true; start() }
    }

    fun stop() {
        running = false
        try { server?.close() } catch (_: Exception) {}
        try { responder?.close() } catch (_: Exception) {}
        try { clientSocket?.close() } catch (_: Exception) {}
        server = null; responder = null; clientSocket = null
        releaseRemoteInput()
        connectedPeer = null
        notifyStatus()
    }

    private fun handleClient(sock: Socket, frameBuffer: ByteBuffer) {
        sock.tcpNoDelay = true
        clientSocket = sock
        connectedPeer = sock.inetAddress.hostAddress
        wantScreen = 1
        notifyStatus()
        val out = DataOutputStream(BufferedOutputStream(sock.getOutputStream(), 64 * 1024))
        // ① 화면 보내기 스레드
        Thread({ sendFrames(sock, out, frameBuffer) }, "duallink-frames").apply { isDaemon = true; start() }
        // ② 입력 받기 (이 스레드)
        try {
            val input = DataInputStream(BufferedInputStream(sock.getInputStream()))
            while (running && !sock.isClosed) {
                when (input.readUnsignedByte()) {
                    DualLink.MSG_KEYS -> applyRemoteKeys(input.readInt())
                    DualLink.MSG_TOUCH -> {
                        val down = input.readUnsignedByte() != 0
                        val x = input.readUnsignedShort()
                        val y = input.readUnsignedShort()
                        if (down) MelonEmulator.onScreenTouch(x.coerceIn(0, 255), y.coerceIn(0, 191)) else MelonEmulator.onScreenRelease()
                    }
                    DualLink.MSG_WANT -> { wantScreen = input.readUnsignedByte() and 1; forceResend = true }
                    else -> throw IllegalStateException("bad message")
                }
            }
        } catch (_: Exception) {
        } finally {
            try { sock.close() } catch (_: Exception) {}
            if (clientSocket === sock) {
                clientSocket = null
                connectedPeer = null
                releaseRemoteInput()
                notifyStatus()
            }
        }
    }

    private fun sendFrames(sock: Socket, out: DataOutputStream, frameBuffer: ByteBuffer) {
        val pixels = IntArray(DualLink.WIDTH * DualLink.HEIGHT * 2)
        val raw = ByteArray(DualLink.PIXELS * 2)
        val packed = ByteArray(DualLink.PIXELS * 2 + 1024)
        val deflater = Deflater(1)          // 가장 빠른 압축 (지연이 더 중요)
        val last = arrayOfNulls<IntArray>(2)
        val sinceSent = IntArray(2)
        val blankFrames = IntArray(2)        // 화면이 한 가지 색으로만 채워진 채 지난 프레임 수
        var autoScreen = wantScreen
        try {
            while (running && !sock.isClosed) {
                if (!MelonEmulator.takeScreenshot()) break        // 다음 프레임까지 기다림 (게임 종료 시 false)
                val ints = frameBuffer.duplicate().order(ByteOrder.nativeOrder()).asIntBuffer()
                ints.position(0)
                ints.get(pixels, 0, minOf(pixels.size, ints.remaining()))
                if (forceResend) { last.fill(null); forceResend = false }
                for (sc in 0..1) blankFrames[sc] = if (isBlank(pixels, sc * DualLink.PIXELS)) blankFrames[sc] + 1 else 0

                val targets = when (screenMode) {
                    MODE_TOP -> intArrayOf(0)
                    MODE_BOTTOM -> intArrayOf(1)
                    MODE_BOTH -> intArrayOf(0, 1)
                    MODE_AUTO -> {
                        // 원하는 화면이 1초 넘게 비어 있고 다른 화면에 내용이 있으면 그쪽으로,
                        // 원하는 화면에 내용이 다시 나오면 되돌아옴 → 한 화면만 쓰는 게임도 자동으로 보임
                        val preferred = wantScreen
                        val other = 1 - preferred
                        autoScreen = when {
                            blankFrames[preferred] > 60 && blankFrames[other] == 0 -> other
                            blankFrames[preferred] == 0 -> preferred
                            else -> autoScreen
                        }
                        intArrayOf(autoScreen)
                    }
                    else -> intArrayOf(wantScreen)
                }
                for (screen in targets) {
                    val offset = screen * DualLink.PIXELS
                    // 바뀌지 않은 화면은 보내지 않음 (2초마다 한 번은 보냄)
                    val prev = last[screen]
                    sinceSent[screen]++
                    if (prev != null && sinceSent[screen] < 120 && sameRange(prev, pixels, offset)) continue
                    last[screen] = pixels.copyOfRange(offset, offset + DualLink.PIXELS)
                    sinceSent[screen] = 0
                    DualLink.toRgb565(pixels, offset, raw)
                    deflater.reset()
                    deflater.setInput(raw)
                    deflater.finish()
                    var n = 0
                    while (!deflater.finished() && n < packed.size) n += deflater.deflate(packed, n, packed.size - n)
                    out.writeByte(DualLink.MSG_FRAME)
                    out.writeByte(screen)
                    out.writeInt(n)
                    out.write(packed, 0, n)
                }
                out.flush()
            }
        } catch (_: Exception) {
        } finally {
            deflater.end()
            try { sock.close() } catch (_: Exception) {}
        }
    }

    /** 화면 전체가 한 가지 색이면 '비어 있음' (게임이 그 화면을 안 쓰는 경우) */
    private fun isBlank(pixels: IntArray, offset: Int): Boolean {
        val first = pixels[offset] or 0xFF000000.toInt()
        var i = 0
        while (i < DualLink.PIXELS) {                // 4픽셀마다 확인 (충분히 정확하고 빠름)
            if ((pixels[offset + i] or 0xFF000000.toInt()) != first) return false
            i += 4
        }
        return true
    }

    private fun sameRange(prev: IntArray, pixels: IntArray, offset: Int): Boolean {
        for (i in 0 until DualLink.PIXELS) if (prev[i] != pixels[offset + i]) return false
        return true
    }

    @Synchronized
    private fun applyRemoteKeys(mask: Int) {
        val changed = mask xor remoteKeys
        if (changed == 0) return
        for (input in Input.SYSTEM_BUTTONS) {
            val bit = 1 shl input.keyCode
            if ((changed and bit) == 0) continue
            if ((mask and bit) != 0) MelonEmulator.onInputDown(input) else MelonEmulator.onInputUp(input)
        }
        remoteKeys = mask
    }

    /** 연결이 끊기면 눌려 있던 버튼·터치를 놓아 줌 (계속 눌린 상태로 남지 않게) */
    private fun releaseRemoteInput() {
        try {
            applyRemoteKeys(0)
            MelonEmulator.onScreenRelease()
        } catch (_: Throwable) {
        }
    }
}
