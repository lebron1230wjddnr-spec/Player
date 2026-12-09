package me.magnum.melonds.ui.cloudsync

import android.content.Context
import android.net.Uri
import androidx.core.content.edit
import androidx.documentfile.provider.DocumentFile
import com.google.android.gms.auth.api.identity.AuthorizationRequest
import com.google.android.gms.auth.api.identity.Identity
import com.google.android.gms.common.api.Scope
import com.google.android.gms.tasks.Tasks
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import me.magnum.melonds.common.uridelegates.UriHandler
import me.magnum.melonds.domain.model.RomScanningStatus
import me.magnum.melonds.domain.model.SaveStateSlot
import me.magnum.melonds.domain.model.rom.Rom
import me.magnum.melonds.domain.repositories.RomsRepository
import me.magnum.melonds.domain.repositories.SaveStatesRepository
import me.magnum.melonds.domain.repositories.SettingsRepository
import org.json.JSONArray
import org.json.JSONObject
import java.io.InputStream
import java.security.MessageDigest
import java.util.Date
import java.util.concurrent.TimeUnit
import kotlin.time.Duration.Companion.milliseconds

/**
 * 구글 계정(드라이브 앱 전용 폴더)으로 게임 진행 이어하기.
 *
 * 클라우드에 올라가는 것
 *  - sav/<세이브 파일>      : 게임 안에서 저장한 세이브 (.sav)
 *  - st/<ROM이름>.ml0~8     : 상태 저장(퀵세이브 포함), 옵션
 *  - rom/<ROM 파일>         : ROM 파일 자체, 옵션 (새 기기에서 ROM 까지 받아오기)
 *  - library.json           : 등록한 게임 목록, 마지막 플레이 시각, 플레이 시간
 *
 * 같은 파일이 양쪽에서 다를 때 (마지막 동기화 때의 MD5 와 비교)
 *  - 이 기기만 바뀜 → 올리기 / 클라우드만 바뀜 → 받기
 *  - 둘 다 바뀜(또는 처음) → 더 최근 것을 쓰고, 진 쪽은 .bak 으로 보관 (기기 쪽: 같은 폴더, 클라우드 쪽: <이름>.bak)
 */
class CloudSync(
    private val context: Context,
    private val romsRepository: RomsRepository,
    private val settingsRepository: SettingsRepository,
    private val saveStatesRepository: SaveStatesRepository,
    private val uriHandler: UriHandler,
) {
    private val prefs = prefs(context)

    private class Counter {
        var up = 0
        var down = 0
        var conflicts = 0
        val errors = mutableListOf<String>()
        val upNames = mutableListOf<String>()
        val downNames = mutableListOf<String>()
    }

    /**
     * 세이브 파일이 전부 0xFF 또는 0x00 이면 "아직 아무것도 저장 안 한 빈 세이브"로 봄.
     * 새 기기에서 게임을 먼저 켜면 이런 빈 세이브가 생기는데, 이게 더 최근 파일이라고 클라우드의 진짜 세이브를 덮으면 안 됨.
     */
    private fun isBlank(uri: Uri): Boolean = try {
        readUri(uri)?.use { input ->
            val buf = ByteArray(64 * 1024)
            var first = -1
            var blank = true
            while (blank) {
                val r = input.read(buf)
                if (r < 0) break
                for (i in 0 until r) {
                    val b = buf[i].toInt() and 0xFF
                    if (first < 0) first = b
                    if (b != first || (b != 0x00 && b != 0xFF)) { blank = false; break }
                }
            }
            blank
        } ?: false
    } catch (e: Exception) {
        false
    }

    private fun savNameFor(rom: Rom) = rom.fileName.replaceAfterLast('.', "sav", "${rom.fileName}.sav")
    private fun baseName(rom: Rom) = rom.fileName.substringBeforeLast('.')

    private fun dirDoc(uri: Uri?): DocumentFile? = try {
        uri?.let { uriHandler.getUriTreeDocument(it) }
    } catch (e: Exception) {
        null
    }

    private suspend fun localRoms(): List<Rom> = romsRepository.getRoms().first().filter { !it.isDsiWareTitle }

    private fun md5(open: () -> InputStream?): String? = try {
        open()?.use { input ->
            val d = MessageDigest.getInstance("MD5")
            val buf = ByteArray(64 * 1024)
            while (true) {
                val r = input.read(buf)
                if (r < 0) break
                d.update(buf, 0, r)
            }
            d.digest().joinToString("") { "%02x".format(it) }
        }
    } catch (e: Exception) {
        null
    }

    private fun readUri(uri: Uri) = context.contentResolver.openInputStream(uri)
    private fun writeBytes(uri: Uri, data: ByteArray) {
        context.contentResolver.openOutputStream(uri, "wt")?.use { it.write(data) } ?: error("쓸 수 없음")
    }

    /**
     * 파일 하나를 양방향으로 맞춤.
     * @param local 이 기기 파일 (없으면 null)
     * @param createLocal 클라우드에서 받을 때 이 기기 파일을 만들어 Uri 를 돌려줌
     * @param backupLocal 이 기기 파일을 .bak 으로 보관
     */
    private fun syncFile(
        api: DriveApi,
        cloudName: String,
        props: Map<String, String>,
        local: DocumentFile?,
        cloud: DriveApi.CloudFile?,
        allCloud: List<DriveApi.CloudFile>,
        createLocal: () -> Uri?,
        backupLocal: (ByteArray) -> Unit,
        c: Counter,
        blankIsEmpty: Boolean = false,
    ) {
        val localOk = local != null && local.length() > 0 && !(blankIsEmpty && cloud != null && isBlank(local.uri))
        if (!localOk && cloud == null) return
        val key = "md5:$cloudName"
        val last = prefs.getString(key, null)
        val localMd5 = if (localOk) md5 { readUri(local!!.uri) } else null
        if (localOk && localMd5 == null) return

        fun upload() {
            api.upload(cloudName, local!!.length(), props, cloud?.id, { readUri(local.uri)!! })
            prefs.edit { putString(key, localMd5) }
            c.up++
            c.upNames += cloudName.substringAfter('/')
        }
        fun download() {
            val data = api.downloadBytes(cloud!!.id)
            if (local != null) {
                // 빈 파일/빈 세이브는 보관할 필요 없음. 같은 이름 파일이 이미 있으면 새로 만들지 않고 그 파일에 씀 (새로 만들면 "이름 (1)"이 생김)
                if (localOk) readUri(local.uri)?.use { it.readBytes() }?.let(backupLocal)
                writeBytes(local.uri, data)
            } else {
                val uri = createLocal() ?: error("파일을 만들 수 없음")
                writeBytes(uri, data)
            }
            prefs.edit { putString(key, cloud.md5) }
            c.down++
            c.downNames += cloudName.substringAfter('/')
        }

        when {
            localOk && cloud != null && localMd5 == cloud.md5 -> prefs.edit { putString(key, localMd5) }
            cloud == null -> upload()
            !localOk -> download()
            else -> {
                val localChanged = localMd5 != last
                val cloudChanged = cloud.md5 != last
                when {
                    localChanged && !cloudChanged -> upload()
                    !localChanged && cloudChanged -> download()
                    else -> {
                        c.conflicts++
                        if (local!!.lastModified() >= cloud.modifiedTime) {
                            // 이 기기 것이 더 최근 → 클라우드 옛 파일은 .bak 으로 복사해 두고 올림
                            allCloud.filter { it.name == "$cloudName.bak" }.forEach { api.delete(it.id) }
                            api.copy(cloud.id, "$cloudName.bak")
                            upload()
                        } else {
                            download()
                        }
                    }
                }
            }
        }
    }

    /**
     * @param full true: [지금 동기화] 버튼 (ROM 받기/올리기, 플레이 기록 포함). false: 자동 동기화 (세이브/상태 저장만)
     */
    suspend fun sync(full: Boolean, onStatus: (String) -> Unit): String = lock.withLock {
        val token = silentToken(context) ?: return "구글 계정 연결이 필요해요 ([구글 계정 연결] 버튼)"
        val api = DriveApi { silentToken(context) ?: token }
        val c = Counter()
        val withStates = prefs.getBoolean(KEY_STATES, true)
        val withRoms = prefs.getBoolean(KEY_ROMS, true)

        onStatus("클라우드 목록 확인 중…")
        var cloud = api.list()

        // 1) 새 기기: 클라우드에 있는데 이 기기에 없는 ROM 받기
        var romsDownloaded = 0
        if (full && withRoms) {
            val local = localRoms()
            val missing = cloud.filter { f ->
                f.name.startsWith("rom/") && !f.name.endsWith(".bak") &&
                    local.none { it.fileName == f.name.removePrefix("rom/") || (f.props["hash"]?.isNotEmpty() == true && it.retroAchievementsHash == f.props["hash"]) }
            }
            if (missing.isNotEmpty()) {
                val folder = settingsRepository.getRomSearchDirectories().firstOrNull()?.let { DocumentFile.fromTreeUri(context, it) }
                    ?: return "ROM을 받을 폴더가 정해지지 않았어요. [ROM 받을 폴더 고르기]를 먼저 눌러 주세요"
                for ((i, f) in missing.withIndex()) {
                    val name = f.name.removePrefix("rom/")
                    try {
                        val doc = folder.findFile(name) ?: folder.createFile("application/octet-stream", name) ?: error("파일 생성 실패")
                        context.contentResolver.openOutputStream(doc.uri, "wt")!!.use { out ->
                            api.download(f.id, out) { got ->
                                onStatus("ROM 받는 중 (${i + 1}/${missing.size}) $name\n${mb(got)} / ${mb(f.size)}")
                            }
                        }
                        romsDownloaded++
                    } catch (e: Exception) {
                        c.errors += "$name: ${e.message}"
                    }
                }
                if (romsDownloaded > 0) {
                    onStatus("받은 ROM 을 목록에 넣는 중…")
                    romsRepository.rescanRoms()
                    delay(1500)
                    var waited = 0
                    while (romsRepository.getRomScanningStatus().value == RomScanningStatus.SCANNING && waited < 600) {
                        delay(1000); waited++
                    }
                }
            }
        }

        // 2) 게임별 세이브 / 상태 저장
        val roms = localRoms()
        for ((i, rom) in roms.withIndex()) {
            onStatus("세이브 맞추는 중 (${i + 1}/${roms.size}) ${rom.name}")
            val hash = rom.retroAchievementsHash
            fun findCloud(name: String, kind: String, slot: String? = null) =
                cloud.firstOrNull { it.name == name }
                    ?: cloud.firstOrNull { hash.isNotEmpty() && it.props["hash"] == hash && it.props["kind"] == kind && it.props["slot"] == slot && !it.name.endsWith(".bak") }
            try {
                val saveDir = dirDoc(settingsRepository.getSaveFileDirectory(rom))
                if (saveDir != null) {
                    val savName = savNameFor(rom)
                    val cloudName = "sav/$savName"
                    syncFile(
                        api, cloudName, mapOf("kind" to "sav", "hash" to hash), saveDir.findFile(savName),
                        findCloud(cloudName, "sav"), cloud,
                        createLocal = { saveDir.createFile("application/octet-stream", savName)?.uri ?: saveDir.findFile(savName)?.uri },
                        backupLocal = { old -> (saveDir.findFile("$savName.bak") ?: saveDir.createFile("application/octet-stream", "$savName.bak"))?.let { writeBytes(it.uri, old) } },
                        c = c,
                        blankIsEmpty = true,
                    )
                }
            } catch (e: Exception) {
                c.errors += "${rom.name} 세이브: ${e.message}"
            }
            if (withStates) try {
                val stateDir = dirDoc(settingsRepository.getSaveStateDirectory(rom))
                if (stateDir != null) {
                    val base = baseName(rom)
                    val files = stateDir.listFiles()
                    for (slot in 0..8) {
                        val fileName = "$base.ml$slot"
                        val cloudName = "st/$fileName"
                        syncFile(
                            api, cloudName, mapOf("kind" to "st", "hash" to hash, "slot" to slot.toString()),
                            files.firstOrNull { it.name == fileName },
                            findCloud(cloudName, "st", slot.toString()), cloud,
                            createLocal = { saveStatesRepository.getRomSaveStateUri(rom, SaveStateSlot(slot, false, null, null)) },
                            backupLocal = { old -> (stateDir.findFile("$fileName.bak") ?: stateDir.createFile("application/octet-stream", "$fileName.bak"))?.let { writeBytes(it.uri, old) } },
                            c = c,
                        )
                    }
                }
            } catch (e: Exception) {
                c.errors += "${rom.name} 상태 저장: ${e.message}"
            }
        }

        // 3) 이 기기 ROM 을 클라우드에 올리기
        var romsUploaded = 0
        if (full && withRoms) {
            cloud = api.list()
            val toUpload = roms.filter { rom ->
                cloud.none { it.name == "rom/${rom.fileName}" || (rom.retroAchievementsHash.isNotEmpty() && it.props["kind"] == "rom" && it.props["hash"] == rom.retroAchievementsHash) }
            }
            for ((i, rom) in toUpload.withIndex()) {
                try {
                    val doc = uriHandler.getUriDocument(rom.uri) ?: continue
                    val size = doc.length()
                    api.upload("rom/${rom.fileName}", size, mapOf("kind" to "rom", "hash" to rom.retroAchievementsHash), null, { readUri(rom.uri)!! }) { sent ->
                        onStatus("ROM 올리는 중 (${i + 1}/${toUpload.size}) ${rom.name}\n${mb(sent)} / ${mb(size)}")
                    }
                    romsUploaded++
                } catch (e: Exception) {
                    c.errors += "${rom.name} ROM 올리기: ${e.message}"
                }
            }
        }

        // 4) 게임 목록 + 플레이 기록
        try {
            onStatus("게임 목록 저장 중…")
            syncLibrary(api, cloud, roms, applyCloud = full)
        } catch (e: Exception) {
            c.errors += "게임 목록: ${e.message}"
        }

        prefs.edit { putLong(KEY_LAST_SYNC, System.currentTimeMillis()) }
        return buildString {
            append("동기화 끝! 올림 ${c.up}개, 받음 ${c.down}개")
            if (c.downNames.isNotEmpty()) append("\n받은 것: " + c.downNames.take(5).joinToString(", ") + if (c.downNames.size > 5) " 외 ${c.downNames.size - 5}개" else "")
            if (c.upNames.isNotEmpty()) append("\n올린 것: " + c.upNames.take(5).joinToString(", ") + if (c.upNames.size > 5) " 외 ${c.upNames.size - 5}개" else "")
            if (romsDownloaded > 0) append(", ROM 받음 ${romsDownloaded}개")
            if (romsUploaded > 0) append(", ROM 올림 ${romsUploaded}개")
            if (c.conflicts > 0) append("\n양쪽이 모두 바뀐 파일 ${c.conflicts}개는 더 최근 것으로 맞추고 옛것은 .bak 으로 보관했어요")
            if (c.errors.isNotEmpty()) append("\n\n문제가 난 항목:\n• " + c.errors.take(10).joinToString("\n• "))
        }
    }

    /** 클라우드에 있는 세이브 / 상태 저장 목록 (.bak 예전 것 포함). 백그라운드 스레드에서 호출 */
    fun cloudSaves(): List<DriveApi.CloudFile> {
        val token = silentToken(context) ?: error("구글 계정 연결이 필요해요")
        val api = DriveApi { silentToken(context) ?: token }
        return api.list()
            .filter { it.name.startsWith("sav/") || it.name.startsWith("st/") }
            .sortedWith(compareBy<DriveApi.CloudFile>({ !it.name.startsWith("sav/") }, { it.name.removeSuffix(".bak") }, { it.name.endsWith(".bak") }))
    }

    /**
     * 클라우드 파일 하나를 골라 이 기기로 받기 (되돌리기용).
     * 이 기기의 원래 파일은 .bak 으로 보관하고, 다음 동기화 때 받은 파일이 클라우드에도 올라가게 기록해 둠.
     */
    suspend fun restore(file: DriveApi.CloudFile): String = lock.withLock {
        val token = silentToken(context) ?: return "구글 계정 연결이 필요해요 ([구글 계정 연결] 버튼)"
        val api = DriveApi { silentToken(context) ?: token }
        val mainName = file.name.removeSuffix(".bak")
        val isSav = mainName.startsWith("sav/")
        val fileName = mainName.substringAfter('/')
        val roms = localRoms()
        val hash = file.props["hash"].orEmpty()
        val rom = roms.firstOrNull { if (isSav) savNameFor(it) == fileName else baseName(it) == fileName.substringBeforeLast('.') }
            ?: roms.firstOrNull { hash.isNotEmpty() && it.retroAchievementsHash == hash }
            ?: return "이 세이브에 맞는 게임이 이 기기 목록에 없어요. ROM을 먼저 받아 주세요"
        val dir = dirDoc(if (isSav) settingsRepository.getSaveFileDirectory(rom) else settingsRepository.getSaveStateDirectory(rom))
            ?: return "저장 폴더를 열 수 없어요"
        val localName = if (isSav) savNameFor(rom) else "${baseName(rom)}.${fileName.substringAfterLast('.')}"
        val data = api.downloadBytes(file.id)
        val existing = dir.findFile(localName)
        if (existing != null && existing.length() > 0) {
            val old = readUri(existing.uri)?.use { it.readBytes() }
            if (old != null) (dir.findFile("$localName.bak") ?: dir.createFile("application/octet-stream", "$localName.bak"))?.let { writeBytes(it.uri, old) }
        }
        val created: Uri? = when {
            existing != null -> existing.uri
            isSav -> dir.createFile("application/octet-stream", localName)?.uri
            else -> {
                val slot = localName.substringAfterLast(".ml").toIntOrNull() ?: return "상태 저장 칸 번호를 알 수 없어요"
                saveStatesRepository.getRomSaveStateUri(rom, SaveStateSlot(slot, false, null, null))
            }
        }
        val target = created ?: return "파일을 만들 수 없어요"
        writeBytes(target, data)
        // 마지막 동기화 기록 = 클라우드의 지금 파일. 그러면 다음 동기화가 "이 기기만 바뀜"으로 보고 받은 파일을 클라우드에도 올림
        val cloudName = (if (isSav) "sav/" else "st/") + localName
        val cloudMain = api.list().firstOrNull { it.name == cloudName }
        prefs.edit { if (cloudMain?.md5 != null) putString("md5:$cloudName", cloudMain.md5) else remove("md5:$cloudName") }
        return "${rom.name}: ${file.name.substringAfter('/')} 을(를) 받았어요" +
            (if (existing != null && existing.length() > 0) "\n원래 이 기기 파일은 $localName.bak 으로 보관했어요" else "")
    }

    private suspend fun syncLibrary(api: DriveApi, cloud: List<DriveApi.CloudFile>, roms: List<Rom>, applyCloud: Boolean) {
        val existing = cloud.firstOrNull { it.name == LIBRARY }
        val entries = mutableMapOf<String, JSONObject>()
        if (existing != null) {
            val arr = JSONObject(String(api.downloadBytes(existing.id))).optJSONArray("games") ?: JSONArray()
            for (i in 0 until arr.length()) arr.getJSONObject(i).let { entries[it.optString("hash").ifEmpty { it.optString("file") }] = it }
        }
        for (rom in roms) {
            val key = rom.retroAchievementsHash.ifEmpty { rom.fileName }
            val e = entries[key]
            val localPlay = rom.totalPlayTime.inWholeMilliseconds
            val localLast = rom.lastPlayed?.time ?: 0L
            if (applyCloud && e != null) {
                // 다른 기기에서 더 많이 했으면 플레이 시간/마지막 플레이 시각을 가져옴
                val cloudPlay = e.optLong("playMs")
                if (cloudPlay > localPlay) romsRepository.addRomPlayTime(rom, (cloudPlay - localPlay).milliseconds)
                val cloudLast = e.optLong("lastPlayed")
                if (cloudLast > localLast) romsRepository.setRomLastPlayed(rom, Date(cloudLast))
            }
            entries[key] = JSONObject()
                .put("name", rom.name)
                .put("file", rom.fileName)
                .put("hash", rom.retroAchievementsHash)
                .put("playMs", maxOf(localPlay, e?.optLong("playMs") ?: 0L))
                .put("lastPlayed", maxOf(localLast, e?.optLong("lastPlayed") ?: 0L))
        }
        val data = JSONObject().put("games", JSONArray(entries.values.toList())).toString().toByteArray()
        api.upload(LIBRARY, data.size.toLong(), emptyMap(), existing?.id, { data.inputStream() })
    }

    companion object {
        private val lock = Mutex()
        const val PREFS = "cloud_sync"
        const val KEY_LINKED = "linked"
        const val KEY_EMAIL = "email"
        const val KEY_AUTO = "auto"
        const val KEY_STATES = "states"
        const val KEY_ROMS = "roms"
        const val KEY_LAST_SYNC = "last_sync"
        private const val LIBRARY = "library.json"
        private const val DRIVE_APPDATA = "https://www.googleapis.com/auth/drive.appdata"

        fun prefs(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

        fun authRequest(): AuthorizationRequest =
            AuthorizationRequest.builder().setRequestedScopes(listOf(Scope(DRIVE_APPDATA))).build()

        /** 이미 허락받은 상태면 토큰, 아니면(로그인 화면이 필요하면) null. 백그라운드 스레드에서 호출 */
        fun silentToken(context: Context): String? = try {
            val r = Tasks.await(Identity.getAuthorizationClient(context).authorize(authRequest()), 30, TimeUnit.SECONDS)
            if (r.hasResolution()) null else r.accessToken
        } catch (e: Exception) {
            null
        }

        fun mb(bytes: Long) = "%.1fMB".format(bytes / 1048576.0)
    }
}
