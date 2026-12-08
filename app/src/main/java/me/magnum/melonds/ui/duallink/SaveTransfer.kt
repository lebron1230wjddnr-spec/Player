package me.magnum.melonds.ui.duallink

import android.content.Context
import android.net.Uri
import androidx.documentfile.provider.DocumentFile
import kotlinx.coroutines.flow.first
import me.magnum.melonds.common.uridelegates.UriHandler
import me.magnum.melonds.domain.model.rom.Rom
import me.magnum.melonds.domain.repositories.RomsRepository
import me.magnum.melonds.domain.repositories.SettingsRepository
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket

/**
 * 세이브 옮기기: 기기를 바꿔도 게임 진행을 이어서 할 수 있게, 게임별 세이브 파일(.sav)을 다른 기기로 보냄.
 *
 * 받는 쪽이 먼저 [받기]를 눌러 기다리고, 보내는 쪽이 [보내기]를 누르면 자동으로 찾아 전송.
 * 같은 게임 찾기: ① 세이브 파일 이름(ROM 파일 이름 기준)이 같으면 ② 이름이 달라도 게임 고유값(해시)이 같으면
 * 덮어쓰기 전에 기존 세이브는 같은 폴더에 .bak 으로 남겨 둠 (실수로 옛 세이브를 받아도 되돌릴 수 있게)
 */
class SaveTransfer(
    private val context: Context,
    private val romsRepository: RomsRepository,
    private val settingsRepository: SettingsRepository,
    private val uriHandler: UriHandler,
) {
    private class Entry(val savName: String, val hash: String, val data: ByteArray)

    private fun savNameFor(rom: Rom) = rom.fileName.replaceAfterLast('.', "sav", "${rom.fileName}.sav")

    private fun saveDir(rom: Rom): DocumentFile? = try {
        uriHandler.getUriTreeDocument(settingsRepository.getSaveFileDirectory(rom))
    } catch (e: Exception) {
        null
    }

    private suspend fun localRoms(): List<Rom> = romsRepository.getRoms().first().filter { !it.isDsiWareTitle }

    /** 보내기: 받는 기기를 찾아서 세이브가 있는 게임을 모두 보냄. 결과 문장을 돌려줌 */
    suspend fun send(hostArg: String?, onStatus: (String) -> Unit): String {
        onStatus("세이브 모으는 중…")
        val entries = mutableListOf<Entry>()
        for (rom in localRoms()) {
            val file = saveDir(rom)?.findFile(savNameFor(rom)) ?: continue
            if (file.length() <= 0) continue
            val data = context.contentResolver.openInputStream(file.uri)?.use { it.readBytes() } ?: continue
            entries += Entry(savNameFor(rom), rom.retroAchievementsHash, data)
        }
        if (entries.isEmpty()) return "보낼 세이브가 없어요"
        onStatus("받는 기기 찾는 중… (세이브 ${entries.size}개)")
        val host = hostArg ?: DualLink.discover(DualLink.SAVE_HELLO, DualLink.SAVE_UDP_PORT)
            ?: return "받는 기기를 찾지 못했어요. 상대 기기에서 [세이브 받기]를 먼저 눌렀는지 확인하세요"
        Socket().use { s ->
            s.connect(InetSocketAddress(host, DualLink.SAVE_TCP_PORT), 5000)
            val out = DataOutputStream(BufferedOutputStream(s.getOutputStream()))
            out.writeInt(entries.size)
            for (e in entries) {
                out.writeUTF(e.savName); out.writeUTF(e.hash); out.writeInt(e.data.size); out.write(e.data)
            }
            out.flush()
            onStatus("보냈어요. 상대 기기 결과 기다리는 중…")
            s.soTimeout = 60000
            return DataInputStream(s.getInputStream()).readUTF()
        }
    }

    /** 받기: 한 번 받을 때까지 기다림. 결과 문장을 돌려줌 */
    suspend fun receive(onStatus: (String) -> Unit): String {
        val responder = DualLink.startResponder(DualLink.SAVE_HELLO, DualLink.SAVE_UDP_PORT)
        try {
            ServerSocket(DualLink.SAVE_TCP_PORT).use { ss ->
                ss.soTimeout = 5 * 60 * 1000
                onStatus("보내는 기기를 기다리는 중 (5분) — 이 기기 주소: " + DualLink.localAddresses().joinToString(", "))
                ss.accept().use { s ->
                    val input = DataInputStream(BufferedInputStream(s.getInputStream()))
                    val count = input.readInt()
                    require(count in 0..10000)
                    val entries = List(count) {
                        val name = input.readUTF(); val hash = input.readUTF(); val len = input.readInt()
                        require(len in 0..(64 * 1024 * 1024))
                        Entry(name, hash, ByteArray(len).also { input.readFully(it) })
                    }
                    onStatus("받은 세이브 ${entries.size}개 저장 중…")
                    val result = apply(entries)
                    DataOutputStream(s.getOutputStream()).apply { writeUTF(result); flush() }
                    return result
                }
            }
        } finally {
            responder?.close()
        }
    }

    private suspend fun apply(entries: List<Entry>): String {
        val roms = localRoms()
        val saved = mutableListOf<String>()
        val missing = mutableListOf<String>()
        for (e in entries) {
            val rom = roms.firstOrNull { savNameFor(it) == e.savName }
                ?: roms.firstOrNull { e.hash.isNotEmpty() && it.retroAchievementsHash == e.hash }
            if (rom == null) { missing += e.savName; continue }
            val dir = saveDir(rom)
            if (dir == null) { missing += e.savName; continue }
            val name = savNameFor(rom)
            val existing = dir.findFile(name)
            if (existing != null && existing.length() > 0) {
                // 기존 세이브 보관 (.bak)
                val old = context.contentResolver.openInputStream(existing.uri)?.use { it.readBytes() }
                if (old != null) {
                    val bak = dir.findFile("$name.bak") ?: dir.createFile("application/octet-stream", "$name.bak")
                    bak?.let { writeBytes(it.uri, old) }
                }
            }
            val target = existing ?: dir.createFile("application/octet-stream", name) ?: dir.findFile(name)
            if (target == null) { missing += e.savName; continue }
            writeBytes(target.uri, e.data)
            saved += rom.name
        }
        return buildString {
            append("세이브 ${saved.size}개를 받았어요")
            if (saved.isNotEmpty()) append(":\n• " + saved.joinToString("\n• "))
            if (missing.isNotEmpty()) append("\n\n이 기기에 같은 게임이 없어서 건너뜀:\n• " + missing.joinToString("\n• "))
        }
    }

    private fun writeBytes(uri: Uri, data: ByteArray) {
        context.contentResolver.openOutputStream(uri, "wt")?.use { it.write(data) }
    }
}
