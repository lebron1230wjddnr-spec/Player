package me.magnum.melonds.ui.duallink

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.os.Bundle
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.widget.Button
import android.widget.GridLayout
import android.widget.LinearLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.Executors
import java.util.zip.Inflater
import kotlin.math.min

/**
 * 받는 기기: 본체가 보내는 DS 화면 하나(위 또는 아래)를 크게 보여 주고,
 * 이 기기의 터치·화면 버튼·컨트롤러 입력을 본체로 보냄.
 * 게임은 본체에서만 돌아가므로 이 기기는 배터리를 적게 씀.
 */
class RemoteScreenActivity : AppCompatActivity() {
    companion object {
        const val EXTRA_HOST = "host"          // null이면 자동으로 찾기
        const val EXTRA_SCREEN = "screen"      // 0=위, 1=아래

        // DS 키 번호 (melonDS Input.keyCode와 같음)
        private const val A = 0; private const val B = 1; private const val SELECT = 2; private const val START = 3
        private const val RIGHT = 4; private const val LEFT = 5; private const val UP = 6; private const val DOWN = 7
        private const val R = 8; private const val L = 9; private const val X = 10; private const val Y = 11
    }

    private lateinit var screenView: RemoteScreenView
    private lateinit var statusText: TextView
    private lateinit var controls: View
    private var screen = 1
    @Volatile private var socket: Socket? = null
    @Volatile private var out: DataOutputStream? = null
    private val sender = Executors.newSingleThreadExecutor()
    @Volatile private var closed = false
    private var touchKeys = 0
    private var padKeys = 0
    private var padAxisKeys = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        screen = intent.getIntExtra(EXTRA_SCREEN, 1)
        screenView = RemoteScreenView(this) { down, x, y -> sendTouch(down, x, y) }
        statusText = TextView(this).apply { setTextColor(Color.LTGRAY); setPadding(16, 8, 16, 8) }

        val swapButton = Button(this).apply {
            text = if (screen == 1) "위 화면 보기" else "아래 화면 보기"
            setOnClickListener {
                screen = 1 - screen
                text = if (screen == 1) "위 화면 보기" else "아래 화면 보기"
                send { it.writeByte(DualLink.MSG_WANT); it.writeByte(screen) }
            }
        }
        val toggleButtons = Button(this).apply {
            text = "버튼"
            setOnClickListener { controls.visibility = if (controls.visibility == View.VISIBLE) View.GONE else View.VISIBLE }
        }
        controls = buildControls()

        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.BLACK)
            addView(LinearLayout(context).apply {
                gravity = Gravity.CENTER_VERTICAL
                addView(swapButton); addView(toggleButtons); addView(statusText)
            })
            addView(screenView, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
            addView(controls)
        })
        connect(intent.getStringExtra(EXTRA_HOST))
    }

    private fun setStatus(s: String) = runOnUiThread { statusText.text = s }

    private fun connect(hostArg: String?) {
        Thread({
            try {
                setStatus("본체 찾는 중…")
                val host = hostArg ?: DualLink.discover(DualLink.SCREEN_HELLO, DualLink.SCREEN_UDP_PORT)
                if (host == null) {
                    setStatus("본체를 찾지 못했어요. 본체에서 '두 기기 연결'을 켰는지, 같은 핫스팟/Wi-Fi인지 확인하거나 주소를 직접 입력하세요")
                    return@Thread
                }
                setStatus("연결 중: $host")
                val s = Socket()
                s.connect(InetSocketAddress(host, DualLink.SCREEN_TCP_PORT), 5000)
                s.tcpNoDelay = true
                socket = s
                out = DataOutputStream(BufferedOutputStream(s.getOutputStream()))
                send { it.writeByte(DualLink.MSG_WANT); it.writeByte(screen) }
                setStatus("연결됨: $host")
                val input = DataInputStream(BufferedInputStream(s.getInputStream(), 64 * 1024))
                val inflater = Inflater()
                val raw = ByteArray(DualLink.PIXELS * 2)
                var packed = ByteArray(64 * 1024)
                while (!closed) {
                    if (input.readUnsignedByte() != DualLink.MSG_FRAME) throw IllegalStateException("잘못된 데이터")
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
                    val px = IntArray(DualLink.PIXELS)
                    DualLink.fromRgb565(raw, px)
                    screenView.submit(which and 1, px)   // 본체가 정한 화면을 그대로 표시 (두 화면이면 위아래로)
                }
            } catch (e: Exception) {
                if (!closed) setStatus("연결 끊김 ${e.message ?: ""}")
            } finally {
                try { socket?.close() } catch (_: Exception) {}
                socket = null; out = null
            }
        }, "duallink-client").apply { isDaemon = true; start() }
    }

    private fun send(block: (DataOutputStream) -> Unit) {
        val o = out ?: return
        sender.execute { try { block(o); o.flush() } catch (_: Exception) {} }
    }

    private fun sendTouch(down: Boolean, x: Int, y: Int) =
        send { it.writeByte(DualLink.MSG_TOUCH); it.writeByte(if (down) 1 else 0); it.writeShort(x); it.writeShort(y) }

    private fun sendKeys() {
        val mask = touchKeys or padKeys or padAxisKeys
        send { it.writeByte(DualLink.MSG_KEYS); it.writeInt(mask) }
    }

    // ── 화면 버튼 (터치) ──
    private fun buildControls(): View {
        val grid = GridLayout(this).apply { columnCount = 6 }
        val buttons = listOf(
            "L" to L, "↑" to UP, "R" to R, "X" to X, "Y" to Y, "SEL" to SELECT,
            "←" to LEFT, "↓" to DOWN, "→" to RIGHT, "A" to A, "B" to B, "START" to START,
        )
        for ((label, key) in buttons) grid.addView(holdButton(label, 1 shl key))
        return grid
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun holdButton(label: String, bit: Int) = Button(this).apply {
        text = label
        isFocusable = false
        setOnTouchListener { v, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> { touchKeys = touchKeys or bit; v.isPressed = true }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { touchKeys = touchKeys and bit.inv(); v.isPressed = false }
            }
            sendKeys()
            true
        }
    }

    // ── 컨트롤러 (프로콘 등): 안드로이드는 버튼 '위치'로 알려 줌 → 닌텐도 배치와 같게 맞춤 ──
    private fun isPad(source: Int) =
        (source and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK ||
            (source and InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD

    private fun padBit(code: Int): Int = when (code) {
        KeyEvent.KEYCODE_BUTTON_B -> 1 shl A          // 오른쪽
        KeyEvent.KEYCODE_BUTTON_A -> 1 shl B          // 아래쪽
        KeyEvent.KEYCODE_BUTTON_Y -> 1 shl X          // 위쪽
        KeyEvent.KEYCODE_BUTTON_X -> 1 shl Y          // 왼쪽
        KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_L2 -> 1 shl L
        KeyEvent.KEYCODE_BUTTON_R1, KeyEvent.KEYCODE_BUTTON_R2 -> 1 shl R
        KeyEvent.KEYCODE_BUTTON_START -> 1 shl START
        KeyEvent.KEYCODE_BUTTON_SELECT -> 1 shl SELECT
        KeyEvent.KEYCODE_DPAD_UP -> 1 shl UP
        KeyEvent.KEYCODE_DPAD_DOWN -> 1 shl DOWN
        KeyEvent.KEYCODE_DPAD_LEFT -> 1 shl LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT -> 1 shl RIGHT
        else -> 0
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val bit = padBit(event.keyCode)
        if (bit != 0 && isPad(event.source)) {
            when (event.action) {
                KeyEvent.ACTION_DOWN -> padKeys = padKeys or bit
                KeyEvent.ACTION_UP -> padKeys = padKeys and bit.inv()
            }
            sendKeys()
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (isPad(event.source) && event.actionMasked == MotionEvent.ACTION_MOVE) {
            var bits = 0
            val hx = event.getAxisValue(MotionEvent.AXIS_HAT_X); val hy = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
            val sx = event.getAxisValue(MotionEvent.AXIS_X); val sy = event.getAxisValue(MotionEvent.AXIS_Y)
            if (hx < -0.5f || sx < -0.5f) bits = bits or (1 shl LEFT)
            if (hx > 0.5f || sx > 0.5f) bits = bits or (1 shl RIGHT)
            if (hy < -0.5f || sy < -0.5f) bits = bits or (1 shl UP)
            if (hy > 0.5f || sy > 0.5f) bits = bits or (1 shl DOWN)
            if (event.getAxisValue(MotionEvent.AXIS_LTRIGGER) > 0.5f || event.getAxisValue(MotionEvent.AXIS_BRAKE) > 0.5f) bits = bits or (1 shl L)
            if (event.getAxisValue(MotionEvent.AXIS_RTRIGGER) > 0.5f || event.getAxisValue(MotionEvent.AXIS_GAS) > 0.5f) bits = bits or (1 shl R)
            padAxisKeys = bits
            sendKeys()
            return true
        }
        return super.dispatchGenericMotionEvent(event)
    }

    override fun onDestroy() {
        closed = true
        try { socket?.close() } catch (_: Exception) {}
        sender.shutdown()
        super.onDestroy()
    }
}

/**
 * 받은 화면을 그리는 뷰. 본체가 한 화면만 보내면 그 화면을 크게, 두 화면을 보내면 위아래(가로 화면이면 좌우)로.
 * 아래 화면(화면 2)이 보일 때만 터치를 DS 좌표(0~255, 0~191)로 바꿔 보냄.
 */
class RemoteScreenView(context: Context, private val onTouch: (Boolean, Int, Int) -> Unit) : View(context) {
    private val bitmaps = arrayOf(
        Bitmap.createBitmap(DualLink.WIDTH, DualLink.HEIGHT, Bitmap.Config.ARGB_8888),
        Bitmap.createBitmap(DualLink.WIDTH, DualLink.HEIGHT, Bitmap.Config.ARGB_8888),
    )
    private val lastSeen = LongArray(2)
    private val rects = arrayOf(Rect(), Rect())
    private val paint = Paint().apply { isFilterBitmap = false }
    private var showing = intArrayOf(1)          // 지금 보이는 화면들

    fun submit(screen: Int, px: IntArray) {
        synchronized(bitmaps) {
            bitmaps[screen].setPixels(px, 0, DualLink.WIDTH, 0, 0, DualLink.WIDTH, DualLink.HEIGHT)
            lastSeen[screen] = System.currentTimeMillis()
        }
        postInvalidateOnAnimation()
    }

    /** 최근 3초 안에 받은 화면들 (정지 화면도 본체가 2초마다 다시 보내므로 3초면 충분) */
    private fun currentScreens(): IntArray {
        val now = System.currentTimeMillis()
        val recent = (0..1).filter { now - lastSeen[it] < 3000 }
        return when {
            recent.size == 2 -> intArrayOf(0, 1)
            recent.size == 1 -> intArrayOf(recent[0])
            else -> intArrayOf(if (lastSeen[0] > lastSeen[1]) 0 else 1)
        }
    }

    private fun layoutFor(screens: IntArray) {
        val w = width; val h = height
        rects[0].setEmpty(); rects[1].setEmpty()
        if (w <= 0 || h <= 0) return
        if (screens.size == 1) {
            val s = min(w / 256f, h / 192f)
            val sw = (256 * s).toInt(); val sh = (192 * s).toInt()
            rects[screens[0]].set((w - sw) / 2, (h - sh) / 2, (w - sw) / 2 + sw, (h - sh) / 2 + sh)
        } else if (min(w / 512f, h / 192f) > min(w / 256f, h / 384f)) {      // 좌우가 더 크게 나오면 좌우
            val s = min(w / 512f, h / 192f)
            val sw = (256 * s).toInt(); val sh = (192 * s).toInt()
            val x0 = (w - sw * 2) / 2; val y0 = (h - sh) / 2
            rects[0].set(x0, y0, x0 + sw, y0 + sh); rects[1].set(x0 + sw, y0, x0 + sw * 2, y0 + sh)
        } else {
            val s = min(w / 256f, h / 384f)
            val sw = (256 * s).toInt(); val sh = (192 * s).toInt()
            val x0 = (w - sw) / 2; val y0 = (h - sh * 2) / 2
            rects[0].set(x0, y0, x0 + sw, y0 + sh); rects[1].set(x0, y0 + sh, x0 + sw, y0 + sh * 2)
        }
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) = layoutFor(showing)

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(Color.BLACK)
        val screens = currentScreens()
        if (!screens.contentEquals(showing) || rects[screens[0]].isEmpty) { showing = screens; layoutFor(screens) }
        synchronized(bitmaps) {
            for (sc in showing) canvas.drawBitmap(bitmaps[sc], null, rects[sc], paint)
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val dst = rects[1]
        if (dst.isEmpty) return false                 // 아래 화면이 안 보이면 터치 없음
        val inside = dst.contains(e.x.toInt(), e.y.toInt())
        val x = ((e.x - dst.left) * 256 / dst.width()).toInt().coerceIn(0, 255)
        val y = ((e.y - dst.top) * 192 / dst.height()).toInt().coerceIn(0, 191)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> onTouch(inside, x, y)
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> onTouch(false, 0, 0)
        }
        return true
    }
}
