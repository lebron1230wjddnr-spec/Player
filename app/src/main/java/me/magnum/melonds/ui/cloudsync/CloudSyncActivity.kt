package me.magnum.melonds.ui.cloudsync

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.view.ViewGroup
import android.widget.Button
import android.widget.CheckBox
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.result.IntentSenderRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.edit
import androidx.lifecycle.lifecycleScope
import com.google.android.gms.auth.api.identity.AuthorizationResult
import com.google.android.gms.auth.api.identity.Identity
import com.google.android.gms.common.api.ApiException
import dagger.hilt.EntryPoint
import dagger.hilt.InstallIn
import dagger.hilt.android.AndroidEntryPoint
import dagger.hilt.android.EntryPointAccessors
import dagger.hilt.components.SingletonComponent
import kotlinx.coroutines.DelicateCoroutinesApi
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.GlobalScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import me.magnum.melonds.common.uridelegates.UriHandler
import me.magnum.melonds.domain.repositories.RomsRepository
import me.magnum.melonds.domain.repositories.SaveStatesRepository
import me.magnum.melonds.domain.repositories.SettingsRepository
import java.text.DateFormat
import java.util.Date
import javax.inject.Inject

/**
 * 구글 계정으로 이어하기 (ROM 목록 ⋮ 메뉴 → 구글 계정 백업)
 */
@AndroidEntryPoint
class CloudSyncActivity : AppCompatActivity() {
    @Inject lateinit var romsRepository: RomsRepository
    @Inject lateinit var settingsRepository: SettingsRepository
    @Inject lateinit var saveStatesRepository: SaveStatesRepository
    @Inject lateinit var uriHandler: UriHandler

    private lateinit var account: TextView
    private lateinit var folder: TextView
    private lateinit var status: TextView
    private var job: Job? = null
    private val prefs by lazy { CloudSync.prefs(this) }

    private val authLauncher = registerForActivityResult(ActivityResultContracts.StartIntentSenderForResult()) { res ->
        try {
            val r = Identity.getAuthorizationClient(this).getAuthorizationResultFromIntent(res.data)
            onAuthorized(r)
        } catch (e: Exception) {
            setStatus("연결이 취소됐거나 실패했어요: ${describe(e)}")
        }
    }

    private val folderLauncher = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri: Uri? ->
        if (uri == null) return@registerForActivityResult
        try {
            contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            settingsRepository.addRomSearchDirectory(uri)
            romsRepository.rescanRoms()
        } catch (e: Exception) {
            setStatus("폴더 권한을 받지 못했어요: ${e.message}")
        }
        refresh()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        title = "구글 계정 백업"
        val pad = (16 * resources.displayMetrics.density).toInt()
        account = TextView(this).apply { textSize = 16f }
        folder = TextView(this).apply { setPadding(0, pad / 2, 0, 0) }
        status = TextView(this).apply { setPadding(0, pad, 0, pad) }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad, pad, pad)
            addView(TextView(context).apply {
                text = "내 구글 드라이브의 '앱 전용 공간'(드라이브 화면엔 안 보이고 이 앱만 씀)에 세이브, 상태 저장, ROM, 플레이 기록을 올려 둡니다.\n" +
                    "새 기기: 앱 설치 → 여기서 [구글 계정 연결] → [ROM 받을 폴더 고르기] → [지금 동기화] 하면 예전 게임과 진행 상황을 그대로 받아와요.\n"
            })
            addView(account)
            addView(button("구글 계정 연결") { connect() })
            addView(checkbox("자동 동기화 (게임을 끄고 목록으로 돌아올 때 세이브만)", CloudSync.KEY_AUTO))
            addView(checkbox("상태 저장(퀵세이브)도 올리기", CloudSync.KEY_STATES))
            addView(checkbox("ROM 파일도 올리고 받기 (용량이 커요, Wi-Fi 권장)", CloudSync.KEY_ROMS))
            addView(folder)
            addView(button("ROM 받을 폴더 고르기 / 바꾸기") { folderLauncher.launch(null) })
            addView(button("지금 동기화") { syncNow() })
            addView(button("클라우드 세이브 골라서 받기 (되돌리기)") { pickCloudSave() })
            addView(status)
            addView(button("연결 끊기 (이 기기에서만)") { disconnect() })
        }
        setContentView(ScrollView(this).apply { addView(col) })
        refresh()
    }

    private fun button(label: String, onClick: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        setOnClickListener { onClick() }
    }

    private fun checkbox(label: String, key: String) = CheckBox(this).apply {
        text = label
        isChecked = prefs.getBoolean(key, true)
        setOnCheckedChangeListener { _, on -> prefs.edit { putBoolean(key, on) } }
    }

    private fun refresh() {
        val linked = prefs.getBoolean(CloudSync.KEY_LINKED, false)
        val last = prefs.getLong(CloudSync.KEY_LAST_SYNC, 0L)
        account.text = if (linked) {
            "연결됨: ${prefs.getString(CloudSync.KEY_EMAIL, null) ?: "구글 계정"}" +
                (if (last > 0) "\n마지막 동기화: " + DateFormat.getDateTimeInstance().format(Date(last)) else "")
        } else {
            "구글 계정이 아직 연결되지 않았어요"
        }
        val dir = settingsRepository.getRomSearchDirectories().firstOrNull()
        folder.text = "ROM 폴더: " + (dir?.lastPathSegment?.substringAfterLast(':')?.ifEmpty { "(저장소 맨 위)" } ?: "아직 없음")
    }

    private fun setStatus(s: String) = runOnUiThread { status.text = s }

    private fun connect() {
        setStatus("구글 계정 확인 중…")
        Identity.getAuthorizationClient(this).authorize(CloudSync.authRequest())
            .addOnSuccessListener { r ->
                val pi = r.pendingIntent
                if (r.hasResolution() && pi != null) {
                    authLauncher.launch(IntentSenderRequest.Builder(pi.intentSender).build())
                } else {
                    onAuthorized(r)
                }
            }
            .addOnFailureListener { e -> setStatus("연결 실패: ${describe(e)}") }
    }

    private fun onAuthorized(r: AuthorizationResult) {
        val token = r.accessToken ?: return setStatus("연결 실패: 토큰을 받지 못했어요")
        prefs.edit { putBoolean(CloudSync.KEY_LINKED, true) }
        lifecycleScope.launch {
            val email = withContext(Dispatchers.IO) { DriveApi { token }.accountEmail() }
            prefs.edit { putString(CloudSync.KEY_EMAIL, email) }
            refresh()
            setStatus("연결됐어요. [지금 동기화]를 눌러 주세요")
        }
    }

    private fun describe(e: Exception): String {
        val code = (e as? ApiException)?.statusCode
        return when (code) {
            10 -> "구글 클라우드 설정(OAuth 클라이언트)이 아직 안 됐거나 맞지 않아요 (코드 10)"
            7 -> "인터넷 연결을 확인해 주세요 (코드 7)"
            16, 12501 -> "취소됨"
            else -> e.message ?: e.javaClass.simpleName
        }
    }

    private fun disconnect() {
        AlertDialog.Builder(this)
            .setMessage("이 기기에서 자동 동기화를 멈춥니다. 클라우드에 올린 파일은 그대로 남아요.")
            .setPositiveButton(android.R.string.ok) { _, _ ->
                prefs.edit { putBoolean(CloudSync.KEY_LINKED, false); remove(CloudSync.KEY_EMAIL) }
                refresh()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun syncNow() {
        if (!prefs.getBoolean(CloudSync.KEY_LINKED, false)) return setStatus("먼저 [구글 계정 연결]을 눌러 주세요")
        if (job?.isActive == true) return
        window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        job = lifecycleScope.launch {
            val result = withContext(Dispatchers.IO) {
                try {
                    CloudSync(applicationContext, romsRepository, settingsRepository, saveStatesRepository, uriHandler).sync(full = true) { setStatus(it) }
                } catch (e: Exception) {
                    "동기화 실패: ${e.message ?: e.javaClass.simpleName}"
                }
            }
            window.clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            setStatus(result)
            refresh()
        }
    }

    private fun newSync() = CloudSync(applicationContext, romsRepository, settingsRepository, saveStatesRepository, uriHandler)

    /** 클라우드에 있는 세이브/상태 저장(예전 것 .bak 포함)을 보여 주고, 고른 것을 이 기기로 받음 */
    private fun pickCloudSave() {
        if (!prefs.getBoolean(CloudSync.KEY_LINKED, false)) return setStatus("먼저 [구글 계정 연결]을 눌러 주세요")
        if (job?.isActive == true) return
        setStatus("클라우드 세이브 목록 확인 중…")
        job = lifecycleScope.launch {
            val files = withContext(Dispatchers.IO) {
                try { newSync().cloudSaves() } catch (e: Exception) { setStatus("목록을 못 받았어요: ${e.message ?: e.javaClass.simpleName}"); null }
            } ?: return@launch
            if (files.isEmpty()) return@launch setStatus("클라우드에 올라간 세이브가 아직 없어요.\n진행이 있는 기기에서 [구글 계정 연결] → [지금 동기화]를 먼저 해 주세요")
            setStatus("")
            val fmt = DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT)
            val labels = files.map { f ->
                val kind = if (f.name.startsWith("sav/")) "세이브" else "상태 저장 " + f.name.removeSuffix(".bak").substringAfterLast(".ml")
                val old = if (f.name.endsWith(".bak")) " · 예전 것(밀려난 쪽)" else ""
                "${f.name.substringAfter('/').removeSuffix(".bak")}\n$kind$old · ${fmt.format(Date(f.modifiedTime))} · ${f.size / 1024}KB"
            }.toTypedArray()
            AlertDialog.Builder(this@CloudSyncActivity)
                .setTitle("받을 세이브 고르기")
                .setItems(labels) { _, i -> confirmRestore(files[i], labels[i]) }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
    }

    private fun confirmRestore(file: DriveApi.CloudFile, label: String) {
        AlertDialog.Builder(this)
            .setMessage("$label\n\n이 파일로 이 기기 것을 바꿀까요? 지금 이 기기 파일은 .bak 으로 보관돼요.\n게임이 켜져 있으면 끄고 하세요.")
            .setPositiveButton(android.R.string.ok) { _, _ ->
                job = lifecycleScope.launch {
                    setStatus("받는 중…")
                    val msg = withContext(Dispatchers.IO) {
                        try { newSync().restore(file) } catch (e: Exception) { "받기 실패: ${e.message ?: e.javaClass.simpleName}" }
                    }
                    setStatus(msg)
                }
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    @EntryPoint
    @InstallIn(SingletonComponent::class)
    interface Deps {
        fun romsRepository(): RomsRepository
        fun settingsRepository(): SettingsRepository
        fun saveStatesRepository(): SaveStatesRepository
        fun uriHandler(): UriHandler
    }

    companion object {
        private var lastAuto = 0L

        /** ROM 목록 화면으로 돌아올 때 호출: 연결돼 있으면 세이브/상태 저장만 조용히 동기화 */
        @OptIn(DelicateCoroutinesApi::class)
        fun autoSync(context: Context) {
            val app = context.applicationContext
            val p = CloudSync.prefs(app)
            if (!p.getBoolean(CloudSync.KEY_LINKED, false) || !p.getBoolean(CloudSync.KEY_AUTO, true)) return
            val now = System.currentTimeMillis()
            if (now - lastAuto < 60_000) return
            lastAuto = now
            val d = EntryPointAccessors.fromApplication(app, Deps::class.java)
            GlobalScope.launch(Dispatchers.IO) {
                try {
                    CloudSync(app, d.romsRepository(), d.settingsRepository(), d.saveStatesRepository(), d.uriHandler()).sync(full = false) { }
                } catch (e: Exception) {
                    // 자동 동기화 실패는 조용히 넘어감 (다음에 다시 시도)
                }
            }
        }
    }
}
