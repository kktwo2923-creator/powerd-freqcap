package com.ktwo.freqcap.data

import java.io.ByteArrayOutputStream
import java.io.File
import java.security.MessageDigest
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.json.JSONObject
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test

class OtaTest {
    private val payload = "test APK bytes".toByteArray()
    private fun hash(data: ByteArray, algo: String) = with(Ota) { MessageDigest.getInstance(algo).digest(data).toHex() }

    private fun sample(channel: Ota.Channel, code: Int = 124, version: String = "1.1.0") = JSONObject()
        .put("project", channel.project).put("hasUpdate", true).put("versionName", version).put("versionCode", code)
        .put("url", "https://ktwo.top:8443/ota/dl/${channel.project}/发布包.${channel.extension}")
        .put("size", payload.size).put("md5", hash(payload, "MD5")).put("changelog", "更新测试")

    @Test fun moduleDisplayRenameStillUpgradesByCode() {
        val channel = Ota.Channel.Module
        val json = sample(channel, 1408, "v1.4.3")
        val update = Ota.parse(channel, 1407, json.toString())!!
        assertEquals(1408, update.code)
        assertEquals("v1.4.3", update.version)
        assertEquals("freqcap-1408.zip", update.fileName)
        assertEquals("/ota/dl/freqcap/发布包.zip", update.url.path)
    }

    @Test fun numericReleaseWorksForBothPreFixAndFixClients() {
        for (channel in Ota.Channel.values()) {
            val module = channel == Ota.Channel.Module
            val version = if (module) "v1.5.3" else "1.5.3"
            val file = if (module) "freqcap-module-v1.5.3-1504-App1504.zip" else "freqcap-1.5.3-1504.apk"
            val offer = sample(channel, 1504, version)
                .put("url", "https://ktwo.top:8443/ota/dl/${channel.project}/$file")
            for (old in listOf(1501, 1502, 1503)) {
                val accepted = Ota.parse(channel, old, offer.toString())!!
                assertEquals(1504, accepted.code)
                assertEquals(version, accepted.version)
            }
            assertNull(Ota.parse(channel, 1504, offer.put("hasUpdate", false).toString()))
        }
    }

    @Test fun ignoresOldEqualAndServerDisabledVersions() {
        val channel = Ota.Channel.App
        val sample = sample(channel)
        assertNull(Ota.parse(channel, 124, sample.toString()))
        assertNull(Ota.parse(channel, 125, sample.toString()))
        assertNull(Ota.parse(channel, 123, sample.put("hasUpdate", false).toString()))
        assertNull(Ota.parse(channel, 124, sample.put("versionCode", 113).put("versionName", "1.0.10").toString()))
    }

    @Test fun rejectsUntrustedOriginsUnexpectedPathsAndBadMetadata() {
        val channel = Ota.Channel.App
        val urls = listOf("http://ktwo.top:8443/ota/dl/freqcap_app/u.apk", "https://example.com/ota/dl/freqcap_app/u.apk",
            "https://ktwo.top:8442/ota/dl/freqcap_app/u.apk", "https://ktwo.top:8443/ota/dl/freqcap/u.apk",
            "https://ktwo.top:8443/ota/dl/freqcap_app/f%2fu.apk", "https://ktwo.top:8443/ota/dl/freqcap_app/u.zip",
            "https://ktwo.top:8443/ota/dl/freqcap_app/u.apk#fragment", "https://u@ktwo.top:8443/ota/dl/freqcap_app/u.apk")
        for (url in urls) assertThrows(IllegalArgumentException::class.java) {
            Ota.parse(channel, 123, sample(channel).put("url", url).toString())
        }
        for ((key, value) in listOf("project" to "kin", "size" to 999_999_999, "versionName" to "../bad", "md5" to "oops")) {
            assertThrows(IllegalArgumentException::class.java) { Ota.parse(channel, 123, sample(channel).put(key, value).toString()) }
        }
    }

    @Test fun verifiesMd5Sha256AndSizeBeforeSayingComplete() {
        val channel = Ota.Channel.App
        val json = sample(channel).put("sha256", hash(payload, "SHA-256"))
        val update = Ota.parse(channel, 123, json.toString())!!
        fun stream(bytes: ByteArray): ByteArray {
            val out = ByteArrayOutputStream()
            val pcts = mutableListOf<Int>()
            Ota.copyVerified(update, bytes.inputStream(), out, {}, pcts::add)
            assertEquals(100, pcts.last())
            return out.toByteArray()
        }
        assertArrayEquals(payload, stream(payload))
        for (bad in listOf(payload.copyOf(payload.size - 1), payload.copyOf(payload.size + 1), ByteArray(payload.size))) {
            assertThrows(IllegalArgumentException::class.java) { stream(bad) }
        }
    }

    @Test fun moduleArchiveMustMatchIdVersionAndContainNativePayload() {
        val channel = Ota.Channel.Module
        val update = Ota.parse(channel, 1407, sample(channel, 1408, "1.4.3").toString())!!
        val file = File.createTempFile("ota-fixture", ".zip")
        try {
            fun zip(id: String, code: Int, extra: String? = null) {
                ZipOutputStream(file.outputStream()).use { z ->
                    val entries = mutableMapOf("module.prop" to "id=$id\nversion=v1.4.3\nversionCode=$code\n",
                        "bin/powerd" to "fixture", "app/api.sh" to "fixture")
                    if (extra != null) entries[extra] = "fixture"
                    entries.forEach { (name, bytes) ->
                        z.putNextEntry(ZipEntry(name)); z.write(bytes.toByteArray()); z.closeEntry()
                    }
                }
            }
            zip("powerd_freqcap", 1408)
            Ota.checkModuleArchive(file, update)
            zip("ktune", 1408)
            assertThrows(IllegalArgumentException::class.java) { Ota.checkModuleArchive(file, update) }
            zip("powerd_freqcap", 1403)
            assertThrows(IllegalArgumentException::class.java) { Ota.checkModuleArchive(file, update) }
            zip("powerd_freqcap", 1408, "../escape")
            assertThrows(IllegalArgumentException::class.java) { Ota.checkModuleArchive(file, update) }
        } finally { file.delete() }
    }
}
