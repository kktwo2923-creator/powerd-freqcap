package com.ktwo.freqcap.data

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import androidx.core.content.FileProvider
import java.io.File
import java.security.MessageDigest

/** A separate provider class also survives platform-specific FileProvider requirements. */
class OtaFileProvider : FileProvider()

internal object OtaInstaller {
    fun verifyApk(context: Context, file: File, update: Ota.Update) {
        val pm = context.packageManager
        // PackageManager and the final system installer both check the archive signing identity.
        @Suppress("DEPRECATION")
        val archive = pm.getPackageArchiveInfo(file.absolutePath, PackageManager.GET_SIGNING_CERTIFICATES)
            ?: error("无法解析下载的 APK")
        @Suppress("DEPRECATION")
        val installed = pm.getPackageInfo(context.packageName, PackageManager.GET_SIGNING_CERTIFICATES)
        require(update.channel == Ota.Channel.App && archive.packageName == context.packageName &&
            archive.longVersionCode == update.code.toLong() && archive.longVersionCode > installed.longVersionCode &&
            archive.versionName == update.version) { "APK 包名或版本与发布信息不匹配" }
        fun signers(info: android.content.pm.PackageInfo): Set<String> =
            info.signingInfo?.apkContentsSigners.orEmpty().map { signer ->
                val digest = MessageDigest.getInstance("SHA-256").digest(signer.toByteArray())
                with(Ota) { digest.toHex() }
            }.toSet()
        val present = signers(installed)
        require(present.isNotEmpty() && present == signers(archive)) { "APK 签名与当前安装不一致" }
    }

    fun installIntent(context: Context, file: File): Intent {
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.ota", file)
        return Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(uri, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
    }
}
