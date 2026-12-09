package me.magnum.melonds.ui.cloudsync

import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder

/**
 * 구글 드라이브 REST API (앱 전용 폴더 appDataFolder 만 사용).
 * 앱 전용 폴더는 사용자 드라이브 용량을 쓰지만 드라이브 화면에는 보이지 않고, 이 앱만 읽고 쓸 수 있음.
 */
class DriveApi(private val tokenProvider: () -> String) {

    class CloudFile(
        val id: String,
        val name: String,
        val size: Long,
        val md5: String?,
        val modifiedTime: Long,
        val props: Map<String, String>,
    )

    class HttpException(val code: Int, message: String) : IOException(message)

    private var token: String = tokenProvider()

    private fun open(url: String, method: String): HttpURLConnection {
        val c = URL(url).openConnection() as HttpURLConnection
        c.requestMethod = method
        c.instanceFollowRedirects = false // 이어 올리기의 308 응답을 리다이렉트로 착각하지 않게
        c.connectTimeout = 20000
        c.readTimeout = 120000
        c.setRequestProperty("Authorization", "Bearer $token")
        return c
    }

    /** 토큰 만료(401)면 한 번 새 토큰으로 다시 시도 */
    private fun <T> withRetry(block: () -> T): T = try {
        block()
    } catch (e: HttpException) {
        if (e.code != 401) throw e
        token = tokenProvider()
        block()
    }

    private fun check(c: HttpURLConnection, vararg ok: Int): Int {
        val code = c.responseCode
        if (code !in ok && code !in 200..299) {
            val body = try { c.errorStream?.bufferedReader()?.readText() } catch (e: Exception) { null }
            throw HttpException(code, "Drive $code: ${body?.take(300)}")
        }
        return code
    }

    private fun readJson(c: HttpURLConnection) = JSONObject(c.inputStream.bufferedReader().use { it.readText() })

    private fun enc(s: String) = URLEncoder.encode(s, "UTF-8")

    fun accountEmail(): String? = try {
        withRetry {
            val c = open("$API/about?fields=user(emailAddress)", "GET")
            check(c)
            readJson(c).optJSONObject("user")?.optString("emailAddress")
        }
    } catch (e: Exception) {
        null
    }

    fun list(): List<CloudFile> = withRetry {
        val out = mutableListOf<CloudFile>()
        var pageToken: String? = null
        do {
            var url = "$API/files?spaces=appDataFolder&pageSize=1000&fields=" +
                enc("nextPageToken,files(id,name,size,md5Checksum,modifiedTime,appProperties)")
            if (pageToken != null) url += "&pageToken=" + enc(pageToken)
            val c = open(url, "GET")
            check(c)
            val json = readJson(c)
            val files = json.optJSONArray("files") ?: JSONArray()
            for (i in 0 until files.length()) {
                val f = files.getJSONObject(i)
                val props = mutableMapOf<String, String>()
                f.optJSONObject("appProperties")?.let { p -> p.keys().forEach { k -> props[k] = p.optString(k) } }
                out += CloudFile(
                    id = f.getString("id"),
                    name = f.getString("name"),
                    size = f.optString("size", "0").toLongOrNull() ?: 0L,
                    md5 = f.optString("md5Checksum").ifEmpty { null },
                    modifiedTime = parseTime(f.optString("modifiedTime")),
                    props = props,
                )
            }
            pageToken = json.optString("nextPageToken").ifEmpty { null }
        } while (pageToken != null)
        out
    }

    /**
     * 새로 올리거나(existingId=null) 기존 파일 내용을 바꿈. 큰 파일(ROM)도 되도록 8MB씩 나눠 올림.
     * source 는 처음부터 읽는 스트림을 매번 새로 열어 줘야 함 (재시도 대비).
     */
    fun upload(
        name: String,
        size: Long,
        props: Map<String, String>,
        existingId: String?,
        source: () -> InputStream,
        onProgress: (Long) -> Unit = {},
    ): String = withRetry {
        val meta = JSONObject().put("name", name)
        if (props.isNotEmpty()) meta.put("appProperties", JSONObject(props))
        val start = if (existingId == null) {
            meta.put("parents", JSONArray().put("appDataFolder"))
            open("$UPLOAD/files?uploadType=resumable&fields=id", "POST")
        } else {
            // HttpURLConnection 은 PATCH 를 못 보내서 POST + 덮어쓰기 헤더로 보냄
            open("$UPLOAD/files/$existingId?uploadType=resumable&fields=id", "POST").also {
                it.setRequestProperty("X-HTTP-Method-Override", "PATCH")
            }
        }
        start.doOutput = true
        start.setRequestProperty("Content-Type", "application/json; charset=UTF-8")
        start.setRequestProperty("X-Upload-Content-Type", "application/octet-stream")
        start.setRequestProperty("X-Upload-Content-Length", size.toString())
        start.outputStream.use { it.write(meta.toString().toByteArray()) }
        check(start)
        val session = start.getHeaderField("Location") ?: throw IOException("업로드 주소를 받지 못함")

        source().use { input ->
            if (size == 0L) {
                val c = open(session, "PUT")
                c.doOutput = true
                c.setFixedLengthStreamingMode(0)
                c.setRequestProperty("Content-Range", "bytes */0")
                c.outputStream.close()
                check(c)
                return@withRetry readJson(c).getString("id")
            }
            val buf = ByteArray(CHUNK)
            var sent = 0L
            while (sent < size) {
                var n = 0
                while (n < CHUNK) {
                    val r = input.read(buf, n, CHUNK - n)
                    if (r < 0) break
                    n += r
                }
                if (n == 0) throw IOException("파일이 예상보다 짧음")
                val c = open(session, "PUT")
                c.doOutput = true
                c.setFixedLengthStreamingMode(n)
                c.setRequestProperty("Content-Range", "bytes $sent-${sent + n - 1}/$size")
                c.outputStream.use { it.write(buf, 0, n) }
                val code = check(c, 308)
                sent += n
                onProgress(sent)
                if (code in 200..299) return@withRetry readJson(c).getString("id")
            }
            throw IOException("업로드가 끝나지 않음")
        }
    }

    fun download(id: String, out: OutputStream, onProgress: (Long) -> Unit = {}) = withRetry {
        val c = open("$API/files/$id?alt=media", "GET")
        check(c)
        c.inputStream.use { input ->
            val buf = ByteArray(256 * 1024)
            var total = 0L
            while (true) {
                val r = input.read(buf)
                if (r < 0) break
                out.write(buf, 0, r)
                total += r
                onProgress(total)
            }
        }
    }

    fun downloadBytes(id: String): ByteArray {
        val bos = java.io.ByteArrayOutputStream()
        download(id, bos)
        return bos.toByteArray()
    }

    /** 덮어쓰기 전에 클라우드 쪽 옛 파일을 복사해 보관 */
    fun copy(id: String, newName: String) = withRetry {
        val c = open("$API/files/$id/copy?fields=id", "POST")
        c.doOutput = true
        c.setRequestProperty("Content-Type", "application/json; charset=UTF-8")
        val meta = JSONObject().put("name", newName).put("parents", JSONArray().put("appDataFolder"))
        c.outputStream.use { it.write(meta.toString().toByteArray()) }
        check(c)
        Unit
    }

    fun delete(id: String) = withRetry {
        val c = open("$API/files/$id", "DELETE")
        check(c, 404)
        Unit
    }

    companion object {
        private const val API = "https://www.googleapis.com/drive/v3"
        private const val UPLOAD = "https://www.googleapis.com/upload/drive/v3"
        private const val CHUNK = 8 * 1024 * 1024 // 256KB 의 배수여야 함

        fun parseTime(s: String?): Long = try {
            if (s.isNullOrEmpty()) 0L else {
                val f = java.text.SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss", java.util.Locale.US)
                f.timeZone = java.util.TimeZone.getTimeZone("UTC")
                f.parse(s.substring(0, 19))?.time ?: 0L
            }
        } catch (e: Exception) {
            0L
        }
    }
}
