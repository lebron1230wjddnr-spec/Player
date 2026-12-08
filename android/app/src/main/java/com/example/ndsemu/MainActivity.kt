package com.example.ndsemu

import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.graphics.Color
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.net.Uri
import android.os.Bundle
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.widget.Button
import android.widget.EditText
import android.widget.GridLayout
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import java.io.File

/**
 * 흐름: [ROM 열기] → 파일 선택기 → (백그라운드) 파일 번호만 넘김 → NativeCore.loadRomFd
 *       → 에뮬 스레드가 1/60초마다 runFrame → 화면 복사 → DualScreenView에 그림
 */
class MainActivity : Activity() {
    private lateinit var screens: DualScreenView
    private lateinit var statusText: TextView
    @Volatile private var running = false
    private var emuThread: Thread? = null
    @Volatile private var keyMask = 0             // 화면 버튼(터치)
    @Volatile private var padKeys = 0             // 게임패드 버튼
    @Volatile private var padAxisKeys = 0         // 게임패드 십자키/스틱/트리거
    @Volatile private var remoteKeys = 0          // 연결된 다른 기기에서 누른 버튼
    @Volatile private var linkServer: LinkServer? = null   // 이 기기가 본체일 때
    private var linkClient: LinkClient? = null              // 이 기기가 화면만 받을 때
    private var romLoaded = false
    private var saveFile: File? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        showLastCrashIfAny()
        screens = DualScreenView(this)
        statusText = TextView(this).apply { setTextColor(Color.LTGRAY); text = "ROM을 열어주세요" }

        val openButton = Button(this).apply {
            text = "ROM 열기"
            setOnClickListener {
                // 저장소 권한 없이, 사용자가 직접 고른 파일 1개만 접근 (Storage Access Framework)
                val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                    addCategory(Intent.CATEGORY_OPENABLE)
                    type = "*/*"
                }
                startActivityForResult(intent, REQ_OPEN_ROM)
            }
        }

        // 화면 선택: 누를 때마다 두 화면 → 위만 → 아래만 순서로 바뀜 (설정은 기억됨)
        val prefs = getSharedPreferences("settings", MODE_PRIVATE)
        screens.mode = runCatching { DualScreenView.Mode.valueOf(prefs.getString("screenMode", "BOTH")!!) }
            .getOrDefault(DualScreenView.Mode.BOTH)
        val modeButton = Button(this).apply {
            text = screens.mode.label
            setOnClickListener {
                val client = linkClient
                if (client != null) {
                    // 받는 기기: 위 ↔ 아래 화면만 바꿔 받음
                    screens.mode = if (screens.mode == DualScreenView.Mode.TOP) DualScreenView.Mode.BOTTOM else DualScreenView.Mode.TOP
                    client.want(if (screens.mode == DualScreenView.Mode.TOP) 0 else 1)
                } else {
                    val modes = DualScreenView.Mode.values()
                    screens.mode = modes[(screens.mode.ordinal + 1) % modes.size]
                    prefs.edit().putString("screenMode", screens.mode.name).apply()
                }
                text = screens.mode.label
            }
        }
        modeButtonRef = modeButton
        Gamepad.swapAB = prefs.getBoolean("swapAB", false)
        val linkButton = Button(this).apply { text = "기기 연결"; setOnClickListener { showLinkDialog() } }

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.BLACK)
            addView(LinearLayout(context).apply {
                gravity = Gravity.CENTER_VERTICAL
                addView(openButton); addView(modeButton); addView(linkButton); addView(statusText)
            })
            addView(screens, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
            addView(buildControls())
        }
        setContentView(root)
    }

    /** 화면 아래 가상 버튼. TODO: 반투명 오버레이 + 블루투스/USB 게임패드 지원 */
    private fun buildControls(): View {
        val grid = GridLayout(this).apply { columnCount = 6 }
        val buttons = listOf(
            "L" to NativeCore.KEY_L, "↑" to NativeCore.KEY_UP, "R" to NativeCore.KEY_R,
            "X" to NativeCore.KEY_X, "Y" to NativeCore.KEY_Y, "SEL" to NativeCore.KEY_SELECT,
            "←" to NativeCore.KEY_LEFT, "↓" to NativeCore.KEY_DOWN, "→" to NativeCore.KEY_RIGHT,
            "A" to NativeCore.KEY_A, "B" to NativeCore.KEY_B, "START" to NativeCore.KEY_START,
        )
        for ((label, bit) in buttons) grid.addView(holdButton(label, bit))
        return grid
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun holdButton(label: String, bit: Int) = Button(this).apply {
        text = label
        setOnTouchListener { v, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> { keyMask = keyMask or bit; v.isPressed = true }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { keyMask = keyMask and bit.inv(); v.isPressed = false }
            }
            applyKeys()
            true
        }
    }

    private var modeButtonRef: Button? = null

    /**
     * 지난번에 앱이 갑자기 꺼졌다면 그 이유를 보여 줌 (C++ 오류 / 코틀린 오류 모두)
     * → 사용자가 이 내용을 그대로 복사해서 알려 주면 원인을 찾을 수 있음
     */
    private fun showLastCrashIfAny() {
        val nativeFile = File(filesDir, "crash_native.txt")
        val javaFile = File(filesDir, "crash_java.txt")
        val report = buildString {
            if (nativeFile.exists() && nativeFile.length() > 0) append(nativeFile.readText())
            if (javaFile.exists() && javaFile.length() > 0) append(javaFile.readText())
        }
        javaFile.delete()
        NativeCore.installCrashHandler(nativeFile.path)       // 파일을 비우고 다음 오류를 기다림
        val prev = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { t, e ->
            try {
                javaFile.writeText("코틀린 오류로 종료됨 (스레드: ${t.name})\n" + android.util.Log.getStackTraceString(e).take(4000))
            } catch (_: Exception) {}
            prev?.uncaughtException(t, e)
        }
        if (report.isBlank()) return
        val text = "지난번 종료 원인 (앱 버전 ${BuildConfig.VERSION_NAME}):\n\n$report"
        AlertDialog.Builder(this)
            .setTitle("앱이 지난번에 비정상 종료됐어요")
            .setMessage(text + "\n\n[복사]를 눌러 이 내용을 그대로 보내 주세요.")
            .setPositiveButton("복사") { _, _ ->
                val cm = getSystemService(CLIPBOARD_SERVICE) as android.content.ClipboardManager
                cm.setPrimaryClip(android.content.ClipData.newPlainText("crash", text))
                toast("복사했어요")
            }
            .setNegativeButton("닫기", null)
            .show()
    }

    /** 버튼 상태 반영: 받는 기기면 본체로 보내고, 본체면 내 버튼 + 연결된 기기 버튼을 합쳐서 적용 */
    private fun applyKeys() {
        val client = linkClient
        val mine = keyMask or padKeys or padAxisKeys      // 터치 버튼 + 게임패드를 함께 사용 가능
        if (client != null) client.sendKeys(mine) else NativeCore.setKeys(mine or remoteKeys)
    }

    /**
     * 두 기기 연결 메뉴.
     * 핫스팟 사용법: 본체 기기에서 핫스팟을 켬 → 다른 기기가 그 핫스팟에 접속 → 아래 메뉴에서 각각 선택
     */
    private fun showLinkDialog() {
        val items = arrayOf(
            "이 기기가 본체 (게임 실행 + 화면 보내기)",
            "화면 받기: 아래 화면 (터치 가능)",
            "화면 받기: 위 화면",
            "주소를 직접 입력해서 받기",
            "연결 끊기",
            "게임패드 A/B 바꾸기 (지금: " + (if (Gamepad.swapAB) "바꿈" else "기본") + ")",
        )
        AlertDialog.Builder(this)
            .setTitle("두 기기로 나눠 보기 (핫스팟 / 같은 Wi-Fi)")
            .setItems(items) { _, which ->
                when (which) {
                    0 -> startHost()
                    1 -> startClient(null, 1)
                    2 -> startClient(null, 0)
                    3 -> askAddress()
                    4 -> stopLink()
                    5 -> {
                        Gamepad.swapAB = !Gamepad.swapAB
                        getSharedPreferences("settings", MODE_PRIVATE).edit().putBoolean("swapAB", Gamepad.swapAB).apply()
                    }
                }
            }
            .show()
    }

    private fun askAddress() {
        val edit = EditText(this).apply { hint = "예: 192.168.43.1" }
        AlertDialog.Builder(this)
            .setTitle("본체 화면에 표시된 주소")
            .setView(edit)
            .setPositiveButton("아래 화면 받기") { _, _ -> startClient(edit.text.toString().trim(), 1) }
            .setNegativeButton("위 화면 받기") { _, _ -> startClient(edit.text.toString().trim(), 0) }
            .show()
    }

    @Volatile private var linkStatus = ""
    private fun setStatus(msg: String) { linkStatus = "  |  $msg"; runOnUiThread { statusText.text = msg } }

    private fun startHost() {
        stopLink()
        if (!romLoaded) toast("본체에서 ROM을 열어 주세요. 연결은 미리 기다려 둡니다")
        linkServer = LinkServer(
            onKeys = { remoteKeys = it; if (romLoaded) applyKeys() },
            onTouch = { d, x, y -> if (romLoaded) NativeCore.setTouch(d, x, y) },
            onStatus = { setStatus(it) },
        ).also { it.start() }
        // 본체는 보통 위 화면을 보여 줌 (아래 화면은 받는 기기로)
        screens.mode = DualScreenView.Mode.TOP
        modeButtonRef?.text = screens.mode.label
    }

    private fun startClient(host: String?, screen: Int) {
        stopLink()
        stopEmulation()          // 받는 기기는 게임을 직접 돌리지 않음 (배터리 절약)
        romLoaded = false
        val client = LinkClient(
            onFrame = { which, px -> screens.submitOne(which, px) },
            onStatus = { setStatus(it) },
        )
        linkClient = client
        screens.mode = if (screen == 0) DualScreenView.Mode.TOP else DualScreenView.Mode.BOTTOM
        modeButtonRef?.text = screens.mode.label
        screens.touchSink = { d, x, y -> client.sendTouch(d, x, y) }
        client.connect(host?.takeIf { it.isNotEmpty() }, screen)
    }

    private fun stopLink() {
        linkServer?.stop(); linkServer = null
        remoteKeys = 0
        linkStatus = ""
        linkClient?.close(); linkClient = null
        screens.touchSink = { d, x, y -> NativeCore.setTouch(d, x, y) }
    }

    /**
     * 게임패드 버튼. 화면 버튼보다 먼저 가로챔
     * (안 그러면 십자키가 화면의 버튼 사이 '포커스 이동'으로 쓰여 버림)
     */
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val bit = Gamepad.keyBit(event.keyCode)
        if (bit != 0 && Gamepad.isPad(event.source)) {
            when (event.action) {
                KeyEvent.ACTION_DOWN -> padKeys = padKeys or bit
                KeyEvent.ACTION_UP -> padKeys = padKeys and bit.inv()
            }
            applyKeys()
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    /** 십자키(HAT)·스틱·아날로그 트리거 */
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (Gamepad.isPad(event.source) && event.actionMasked == MotionEvent.ACTION_MOVE) {
            padAxisKeys = Gamepad.axisBits(event) and Gamepad.AXIS_MASK
            applyKeys()
            return true
        }
        return super.dispatchGenericMotionEvent(event)
    }

    override fun onDestroy() { stopLink(); super.onDestroy() }

    @Deprecated("Activity 기본 API 사용 (의존성 최소화)")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        val uri = data?.data
        if (requestCode == REQ_OPEN_ROM && resultCode == RESULT_OK && uri != null) loadRom(uri)
    }

    @Volatile private var loading = false

    /**
     * 예전 방식(파일 전체를 바이트 배열로 읽기)은 512MB 게임에서
     * UI 스레드가 수십 초 막히고 메모리가 2배(1GB+) 필요 → 앱이 멈추거나 강제 종료.
     * 지금: 백그라운드 스레드에서 파일 디스크립터만 넘기고, C++가 필요한 부분만 그때그때 읽음(pread).
     */
    private fun loadRom(uri: Uri) {
        if (loading) return
        loading = true
        if (linkClient != null) stopLink()   // 받는 기기였다면 연결을 끊고 본체로
        stopEmulation()
        romLoaded = false
        statusText.text = "불러오는 중…"
        Thread({
            val err: String? = try {
                contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                    NativeCore.loadRomFd(pfd.fd)
                } ?: "파일을 열 수 없습니다"
            } catch (e: Exception) {
                "파일을 열 수 없습니다: ${e.message}"
            }
            val saveData = if (err == null) {
                // 세이브: 앱 내부 저장소 saves/<게임코드_제목>.sav (다른 앱은 접근 불가)
                val f = File(File(filesDir, "saves").apply { mkdirs() }, NativeCore.gameId() + ".sav")
                saveFile = f
                if (f.exists()) f.readBytes() else null
            } else null
            saveData?.let { NativeCore.loadSave(it) }
            runOnUiThread {
                loading = false
                if (err != null) {
                    statusText.text = "불러오기 실패"
                    toast("불러오기 실패: $err")
                } else {
                    romLoaded = true
                    startEmulation()
                }
            }
        }, "rom-loader").start()
    }

    private fun startEmulation() {
        if (running) return
        running = true
        emuThread = Thread({
            val top = IntArray(NativeCore.WIDTH * NativeCore.HEIGHT)
            val bottom = IntArray(NativeCore.WIDTH * NativeCore.HEIGHT)
            val frameNs = 1_000_000_000L / 60
            var next = System.nanoTime()
            var frames = 0
            val audio = createAudioTrack()
            val pcm = ShortArray(2048 * 2)
            audio?.play()
            while (running) {
                NativeCore.runFrame()
                NativeCore.copyScreens(top, bottom)
                screens.submitFrame(top, bottom)
                linkServer?.offerFrame(top, bottom)          // 연결된 기기가 있으면 화면 전송
                if (audio != null) {
                    // 소리를 '막히는 방식'으로 써서 속도를 맞춤: 오디오 버퍼가 차 있으면 기다림 → 게임 속도 = 소리 속도
                    val n = NativeCore.readAudio(pcm)
                    if (n > 0) audio.write(pcm, 0, n * 2, AudioTrack.WRITE_BLOCKING)
                    if (++frames % 30 == 0) { val s = NativeCore.status() + linkStatus; runOnUiThread { statusText.text = s } }
                    if (frames % 60 == 0) flushSave()
                    continue
                }
                if (++frames % 30 == 0) { val s = NativeCore.status() + linkStatus; runOnUiThread { statusText.text = s } }
                if (frames % 60 == 0) flushSave()              // 1초마다 바뀐 세이브를 파일로
                // (소리 장치가 없을 때만) 60fps 맞추기: 너무 빠르면 기다림
                next += frameNs
                val wait = next - System.nanoTime()
                if (wait > 0) Thread.sleep(wait / 1_000_000, (wait % 1_000_000).toInt())
                else next = System.nanoTime()
            }
            audio?.run { stop(); release() }
        }, "emu-thread").apply { start() }
    }

    /** 32768Hz 스테레오 16비트 출력. 버퍼는 약 4프레임(≈70ms): 짧을수록 반응이 빠르지만 끊김 위험 */
    private fun createAudioTrack(): AudioTrack? = try {
        val format = AudioFormat.Builder()
            .setSampleRate(NativeCore.SAMPLE_RATE)
            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
            .build()
        val minBytes = AudioTrack.getMinBufferSize(NativeCore.SAMPLE_RATE, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT)
        AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setAudioFormat(format)
            .setBufferSizeInBytes(maxOf(minBytes, 547 * 4 * 4))
            .setTransferMode(AudioTrack.MODE_STREAM)
            .build()
    } catch (e: Exception) { null }   // 소리 장치가 없으면 소리 없이 시간 기준으로 실행

    private fun stopEmulation() {
        running = false
        emuThread?.join()
        emuThread = null
        flushSave()
    }

    /** 바뀐 세이브가 있으면 임시 파일에 쓴 뒤 바꿔치기 (쓰는 도중 꺼져도 기존 세이브가 깨지지 않게) */
    private fun flushSave() {
        val file = saveFile ?: return
        val data = NativeCore.takeSaveIfDirty() ?: return
        val tmp = File(file.path + ".tmp")
        tmp.writeBytes(data)
        if (!tmp.renameTo(file)) { file.delete(); tmp.renameTo(file) }
    }

    override fun onPause() { super.onPause(); stopEmulation() }
    override fun onResume() { super.onResume(); if (romLoaded && !running && !loading) startEmulation() }

    private fun toast(msg: String) = Toast.makeText(this, msg, Toast.LENGTH_LONG).show()

    companion object { private const val REQ_OPEN_ROM = 1 }
}
