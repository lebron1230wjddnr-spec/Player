package me.magnum.melonds.ui.duallink

import android.content.Intent
import android.os.Bundle
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.lifecycle.lifecycleScope
import dagger.hilt.android.AndroidEntryPoint
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import me.magnum.melonds.common.uridelegates.UriHandler
import me.magnum.melonds.domain.repositories.RomsRepository
import me.magnum.melonds.domain.repositories.SettingsRepository
import javax.inject.Inject

/**
 * 두 기기 연결 메뉴 (ROM 목록 ⋮ 메뉴 → 두 기기 연결)
 *  - 화면 받기: 본체(게임 실행 중인 기기)의 위/아래 화면을 이 기기에 띄움
 *  - 세이브 보내기/받기: 기기를 바꿔서 이어하기
 */
@AndroidEntryPoint
class DualLinkActivity : AppCompatActivity() {
    @Inject lateinit var romsRepository: RomsRepository
    @Inject lateinit var settingsRepository: SettingsRepository
    @Inject lateinit var uriHandler: UriHandler

    private lateinit var status: TextView
    private var job: Job? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        title = "두 기기 연결"
        val pad = (16 * resources.displayMetrics.density).toInt()
        status = TextView(this).apply { setPadding(0, pad, 0, pad) }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad, pad, pad)
            addView(TextView(context).apply {
                text = "준비: 한 기기에서 핫스팟을 켜고, 다른 기기를 그 핫스팟에 접속하세요 (같은 Wi-Fi여도 됩니다).\n\n" +
                    "화면 나눠 보기: 본체에서 게임을 켠 뒤 일시정지 메뉴 → '두 기기 연결(화면 보내기)'을 누르고, 이 기기에서 아래 버튼을 누르세요."
            })
            addView(button("화면 받기: 아래 화면 (터치 가능)") { openRemote(null, 1) })
            addView(button("화면 받기: 위 화면") { openRemote(null, 0) })
            addView(button("주소 직접 입력해서 화면 받기") { askAddress { openRemote(it, 1) } })
            addView(TextView(context).apply {
                text = "\n세이브 옮기기 (기기를 바꿔서 이어하기): 받을 기기에서 [세이브 받기]를 먼저 누르고, 보낼 기기에서 [세이브 보내기]를 누르세요. " +
                    "두 기기에 같은 게임(ROM)이 있어야 합니다. 받는 쪽의 기존 세이브는 .bak 파일로 남겨 둡니다."
            })
            addView(button("세이브 받기") { receiveSaves() })
            addView(button("세이브 보내기") { sendSaves(null) })
            addView(button("주소 직접 입력해서 세이브 보내기") { askAddress { sendSaves(it) } })
            addView(status)
        }
        setContentView(ScrollView(this).apply { addView(col) })
    }

    private fun button(label: String, onClick: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        setOnClickListener { onClick() }
    }

    private fun askAddress(onOk: (String) -> Unit) {
        val edit = EditText(this).apply { hint = "예: 192.168.43.1" }
        AlertDialog.Builder(this)
            .setTitle("상대 기기 주소")
            .setView(edit)
            .setPositiveButton(android.R.string.ok) { _, _ -> edit.text.toString().trim().takeIf { it.isNotEmpty() }?.let(onOk) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun openRemote(host: String?, screen: Int) {
        startActivity(Intent(this, RemoteScreenActivity::class.java).apply {
            putExtra(RemoteScreenActivity.EXTRA_HOST, host)
            putExtra(RemoteScreenActivity.EXTRA_SCREEN, screen)
        })
    }

    private fun transfer() = SaveTransfer(applicationContext, romsRepository, settingsRepository, uriHandler)

    private fun setStatus(s: String) = runOnUiThread { status.text = s }

    private fun receiveSaves() {
        job?.cancel()
        job = lifecycleScope.launch {
            val result = withContext(Dispatchers.IO) {
                try { transfer().receive { setStatus(it) } } catch (e: Exception) { "받기 실패: ${e.message ?: e.javaClass.simpleName}" }
            }
            setStatus(result)
        }
    }

    private fun sendSaves(host: String?) {
        job?.cancel()
        job = lifecycleScope.launch {
            val result = withContext(Dispatchers.IO) {
                try { transfer().send(host) { setStatus(it) } } catch (e: Exception) { "보내기 실패: ${e.message ?: e.javaClass.simpleName}" }
            }
            setStatus(result)
        }
    }
}
