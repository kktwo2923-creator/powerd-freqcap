package com.ktwo.freqcap.data

import java.io.File
import java.io.FileOutputStream
import java.net.HttpURLConnection
import java.net.URL
import org.json.JSONObject

/** 云更新：检查 / 下载（后端 https://ktwo.top:8443/ota，项目名区分 kin 与 freqcap） */
object Ota {
    const val BASE = "https://ktwo.top:8443/ota"

    data class Info(
        val hasUpdate: Boolean,
        val versionCode: Int,
        val versionName: String,
        val url: String,
        val md5: String,
        val size: Long,
        val changelog: String,
        val force: Boolean,
    )

    private fun get(urlStr: String, timeoutMs: Int = 12_000): String {
        val c = URL(urlStr).openConnection() as HttpURLConnection
        c.connectTimeout = timeoutMs
        c.readTimeout = timeoutMs
        c.requestMethod = "GET"
        c.setRequestProperty("User-Agent", "freqcap-app")
        try {
            val code = c.responseCode
            if (code !in 200..299) error("HTTP $code")
            return c.inputStream.use { it.readBytes() }.toString(Charsets.UTF_8)
        } finally {
            c.disconnect()
        }
    }

    /** 检查 APP 更新；失败抛异常由调用方提示 */
    fun check(project: String = "freqcap_app", code: Int): Info {
        val txt = get("$BASE/api/check?project=$project&code=$code")
        val o = JSONObject(txt.trim())
        return Info(
            hasUpdate = o.optBoolean("hasUpdate", false),
            versionCode = o.optInt("versionCode", 0),
            versionName = o.optString("versionName", ""),
            url = o.optString("url", ""),
            md5 = o.optString("md5", ""),
            size = o.optLong("size", 0L),
            changelog = o.optString("changelog", ""),
            force = o.optBoolean("force", false),
        )
    }

        private fun md5Of(f: File): String {
        val d = java.security.MessageDigest.getInstance("MD5")
        f.inputStream().use { ins ->
            val buf = ByteArray(128 * 1024)
            while (true) {
                val n = ins.read(buf)
                if (n <= 0) break
                d.update(buf, 0, n)
            }
        }
        return d.digest().joinToString("") { "%02x".format(it) }
    }

    /**
     * 下载到 dest，返回文件。
     *
     * 弱网优化（实测服务端偶发 `recv` 中断，5.6MB 只能拿到 3MB）：
     *  - **断点续传**：保留 `<dest>.part`，下次用 `Range: bytes=<已下字节>-` 续传；
     *    服务端不支持 Range（返回 200 而非 206）时自动回退成整包重下。
     *  - **自动重试**：默认 3 次，间隔 1.2s / 2.4s 递增。
     *  - **完整性校验**：给了 expectedSize/expectedMd5 就校验；md5 不匹配会删掉 .part
     *    重新整包下载（避免坏块被续传固化）。
     */
    fun download(
        urlStr: String,
        dest: File,
        expectedMd5: String = "",
        expectedSize: Long = 0L,
        maxAttempt: Int = 3,
        onProgress: ((Int) -> Unit)? = null,
    ): File {
        dest.parentFile?.mkdirs()
        val tmp = File(dest.path + ".part")
        var lastErr: Throwable? = null

        for (attempt in 1..maxAttempt) {
            try {
                val fetched = downloadOnce(urlStr, tmp, expectedSize, onProgress)

                // 大小校验：对不上就当这次失败，交给下一轮重试（.part 保留，可续传）
                if (expectedSize > 0 && fetched != expectedSize) {
                    error("大小不符（已下载 $fetched / 期望 $expectedSize）")
                }
                // md5 校验：不匹配说明内容坏了，删掉 .part 强制整包重下
                if (expectedMd5.isNotEmpty()) {
                    val got = md5Of(tmp)
                    if (!got.equals(expectedMd5, true)) {
                        tmp.delete()
                        error("校验失败（md5 不符），已清除缓存重新下载")
                    }
                }

                if (dest.exists()) dest.delete()
                if (!tmp.renameTo(dest)) error("保存失败")
                return dest
            } catch (e: Throwable) {
                lastErr = e
                if (attempt < maxAttempt) {
                    try {
                        Thread.sleep(1_200L * attempt)
                    } catch (_: InterruptedException) {
                    }
                }
            }
        }
        throw Exception(
            lastErr?.message?.takeIf { it.isNotBlank() }?.let { "下载失败：$it" } ?: "下载失败"
        )
    }

    /** 单次下载，支持 Range 续传；返回最终文件字节数 */
    private fun downloadOnce(
        urlStr: String,
        tmp: File,
        expectedSize: Long,
        onProgress: ((Int) -> Unit)?,
    ): Long {
        val start = if (tmp.exists()) tmp.length() else 0L
        val c = URL(urlStr).openConnection() as HttpURLConnection
        c.connectTimeout = 15_000
        c.readTimeout = 45_000
        c.instanceFollowRedirects = true
        c.setRequestProperty("User-Agent", "freqcap-app")
        if (start > 0) c.setRequestProperty("Range", "bytes=$start-")
        try {
            val code = c.responseCode
            // 416：请求的区间超出文件范围（本地 .part 比远端还大，说明缓存坏了）→ 重下
            if (code == 416) {
                tmp.delete()
                error("缓存异常，已重置")
            }
            if (code !in 200..299) error("HTTP $code")

            // 206 = 服务端接受了 Range，接着写；200 = 不支持续传，从头写
            val resume = (code == 206) && start > 0
            val base = if (resume) start else 0L
            if (!resume && tmp.exists()) tmp.delete()

            val len = c.contentLengthLong            // 本次请求返回的字节数
            // 总大小：优先用服务端给的（206 时是剩余量），否则用元信息里的
            val total = when {
                len > 0 -> base + len
                expectedSize > 0 -> expectedSize
                else -> -1L
            }

            var done = base
            c.inputStream.use { ins ->
                FileOutputStream(tmp, resume).use { out ->
                    val buf = ByteArray(128 * 1024)
                    while (true) {
                        val n = ins.read(buf)
                        if (n <= 0) break
                        out.write(buf, 0, n)
                        done += n
                        if (onProgress != null && total > 0) {
                            onProgress(((done * 100) / total).toInt().coerceIn(0, 100))
                        }
                    }
                    out.flush()
                }
            }
            return done
        } finally {
            c.disconnect()
        }
    }
}
