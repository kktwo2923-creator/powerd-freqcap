package com.ktwo.freqcap.data

import java.io.File
import java.io.IOException
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URI
import java.security.MessageDigest
import java.util.Locale
import java.util.zip.ZipFile
import org.json.JSONObject
import org.json.JSONTokener

/** Transport and metadata for the existing FreqCap update service. No install side effects. */
internal object Ota {
    private const val HOST = "ktwo.top"
    private const val PORT = 8443
    private const val BASE = "https://$HOST:$PORT/ota"
    private const val META_MAX = 64 * 1024

    enum class Channel(val project: String, val extension: String, val maxBytes: Long) {
        App("freqcap_app", "apk", 64L * 1024 * 1024),
        Module("freqcap", "zip", 128L * 1024 * 1024),
    }

    data class Update(
        val channel: Channel,
        val code: Int,
        val version: String,
        val url: URI,
        val size: Long,
        val sha256: String?,
        val md5: String?,
        val changelog: String,
    ) {
        val fileName get() = "${channel.project}-$code.${channel.extension}"
    }

    fun check(channel: Channel, localCode: Int): Update? {
        require(localCode > 0)
        val url = URI("$BASE/api/check?project=${channel.project}&code=$localCode")
        return request(url, 12_000) { conn ->
            val deadline = System.nanoTime() + 24_000_000_000L
            val bytes = conn.inputStream.use { readBounded(it, META_MAX, deadline) }
            parse(channel, localCode, bytes.toString(Charsets.UTF_8))
        }
    }

    internal fun parse(channel: Channel, localCode: Int, body: String): Update? {
        val tokens = JSONTokener(body)
        val o = tokens.nextValue() as? JSONObject ?: error("更新响应格式无效")
        require(tokens.nextClean() == '\u0000' && o.opt("project") == channel.project) { "更新项目不匹配" }
        val flag = o.opt("hasUpdate") as? Boolean ?: error("更新响应缺少状态")
        val code = strictNumber(o.opt("versionCode"))?.takeIf { it in 1..Int.MAX_VALUE.toLong() }
        if (!flag) return null
        require(code != null) { "更新版本代码无效" }
        // Display versions can move down (e.g. module 1.4.7 -> 1.4.3). Only a greater code is eligible.
        if (code <= localCode) return null
        val version = (o.opt("versionName") as? String).orEmpty().trim()
        require(Regex("[vV]?[0-9]+(?:\\.[0-9]+){1,3}(?:[-+][A-Za-z0-9._-]{1,24})?").matches(version) && version.length <= 48) {
            "更新版本名称无效"
        }
        val size = requireNotNull(strictNumber(o.opt("size"))?.takeIf { it in 1..channel.maxBytes }) { "更新包大小无效" }
        fun digest(key: String, length: Int): String? {
            val value = o.opt(key)
            if (value == null || value == JSONObject.NULL || value == "") return null
            require(value is String && value.length == length && value.all { it in "0123456789abcdefABCDEF" }) { "更新包校验字段无效" }
            return value.lowercase(Locale.ROOT)
        }
        val sha256 = digest("sha256", 64)
        val md5 = digest("md5", 32)
        require(sha256 != null || md5 != null) { "更新包缺少校验值" }
        val url = artifactUri(channel, (o.opt("url") as? String).orEmpty())
        val notes = (o.opt("changelog") as? String).orEmpty().take(1600)
        return Update(channel, code.toInt(), version, url, size, sha256, md5, notes)
    }

    private fun strictNumber(value: Any?): Long? = (value as? Number)?.toString()?.toLongOrNull()

    private fun artifactUri(channel: Channel, value: String): URI {
        require(value.length in 1..2048) { "更新地址无效" }
        val uri = URI(value)
        val prefix = "/ota/dl/${channel.project}/"
        val path = uri.path.orEmpty()
        val name = path.removePrefix(prefix)
        require(path.startsWith(prefix) && name.isNotEmpty() && name.none { it == '/' || it == '\\' || it.isISOControl() } &&
            name.endsWith(".${channel.extension}", ignoreCase = true) && uri.rawQuery == null && trusted(uri)) { "更新地址不属于发布源" }
        return URI(uri.toASCIIString())
    }

    private fun trusted(uri: URI): Boolean = uri.scheme.equals("https", true) && uri.host.equals(HOST, true) &&
        uri.port == PORT && uri.rawUserInfo == null && uri.rawFragment == null

    internal fun <T> request(url: URI, readTimeout: Int, consume: (HttpURLConnection) -> T): T {
        require(trusted(url)) { "不受信任的更新地址" }
        val conn = url.toURL().openConnection() as HttpURLConnection
        conn.instanceFollowRedirects = false
        conn.connectTimeout = 10_000
        conn.readTimeout = readTimeout
        conn.setRequestProperty("User-Agent", "FreqCap-OTA")
        conn.setRequestProperty("Accept-Encoding", "identity")
        try {
            val status = conn.responseCode
            if (status != 200) throw IOException("更新服务器返回 HTTP $status")
            return consume(conn)
        } finally {
            conn.disconnect()
        }
    }

    private fun readBounded(stream: InputStream, maxBytes: Int, deadline: Long? = null): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        val buf = ByteArray(4096)
        while (true) {
            if (deadline != null && System.nanoTime() - deadline >= 0) throw IOException("读取更新信息超时")
            val n = stream.read(buf)
            if (n < 0) break
            require(out.size() + n <= maxBytes) { "更新响应过大" }
            out.write(buf, 0, n)
        }
        return out.toByteArray()
    }

    fun download(update: Update, dir: File, ensureActive: () -> Unit, progress: (Int) -> Unit): File {
        check(dir.isDirectory || dir.mkdirs()) { "无法创建更新缓存" }
        val tmp = File.createTempFile("download-", ".part", dir)
        try {
            val dest = File(dir, update.fileName)
            request(artifactUri(update.channel, update.url.toString()), 20_000) { conn ->
                val length = conn.contentLengthLong
                require(length == -1L || length == update.size) { "更新包大小与服务器声明不符" }
                val deadline = System.nanoTime() + 180_000_000_000L
                conn.inputStream.use { input ->
                    tmp.outputStream().use { out ->
                        copyVerified(update, input, out, {
                            ensureActive()
                            if (System.nanoTime() - deadline >= 0) throw IOException("下载超时")
                        }, progress)
                    }
                }
            }
            ensureActive()
            check(tmp.renameTo(dest)) { "无法保存更新包" }
            return dest
        } finally {
            tmp.delete()
        }
    }

    internal fun copyVerified(update: Update, input: InputStream, output: java.io.OutputStream,
                              ensureActive: () -> Unit, progress: (Int) -> Unit) {
        val sha = update.sha256?.let { MessageDigest.getInstance("SHA-256") }
        val md5 = update.md5?.let { MessageDigest.getInstance("MD5") }
        var done = 0L
        var shown = -1
        val buf = ByteArray(64 * 1024)
        while (true) {
            ensureActive()
            val n = input.read(buf)
            if (n < 0) break
            done += n
            require(done <= update.size) { "下载超过声明大小" }
            output.write(buf, 0, n)
            sha?.update(buf, 0, n)
            md5?.update(buf, 0, n)
            val pct = (done * 100 / update.size).toInt().coerceAtMost(99)
            if (shown != pct) { progress(pct); shown = pct }
        }
        ensureActive()
        require(done == update.size) { "更新包下载不完整" }
        require(sha?.digest()?.toHex() == update.sha256 && md5?.digest()?.toHex() == update.md5) { "更新包校验失败" }
        progress(100)
    }

    internal fun checkModuleArchive(file: File, update: Update) {
        require(update.channel == Channel.Module)
        ZipFile(file).use { zip ->
            val meta = zip.getEntry("module.prop") ?: error("缺少模块描述文件")
            require(!meta.isDirectory && meta.size in 1..16384) { "模块描述无效" }
            val bytes = zip.getInputStream(meta).use { readBounded(it, 16384) }
            val items = bytes.toString(Charsets.UTF_8).lineSequence().map { it.trim() }.toList()
            fun get(key: String) = items.filter { it.startsWith("$key=") }.singleOrNull()?.substringAfter('=')
            require(get("id") == "powerd_freqcap" && get("versionCode")?.toIntOrNull() == update.code &&
                get("version")?.trimStart('v', 'V') == update.version.trimStart('v', 'V')) { "下载的模块身份或版本不匹配" }
            var metas = 0
            val entries = zip.entries()
            while (entries.hasMoreElements()) {
                val name = entries.nextElement().name
                if (name == "module.prop") ++metas
                require(name.isNotEmpty() && !name.startsWith('/') && '\\' !in name &&
                    name.split('/').none { it == ".." || it == "." } && name.none { it.isISOControl() }) { "模块压缩包路径无效" }
            }
            require(metas == 1 && zip.getEntry("bin/powerd")?.isDirectory == false &&
                zip.getEntry("app/api.sh")?.isDirectory == false) { "不是完整的原生 FreqCap 模块" }
        }
    }

    internal fun ByteArray.toHex(): String = joinToString("") { "%02x".format(Locale.ROOT, it.toInt() and 255) }
}
