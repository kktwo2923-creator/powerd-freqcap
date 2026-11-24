package com.ktwo.freqcap.ui

import android.content.Context
import android.graphics.BitmapFactory
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/**
 * 自定义背景图（替代氛围光斑）。
 * 图片复制到应用私有目录，后台按屏幕尺寸降采样解码，缓存一张即可，滚动零额外开销。
 */
object BackgroundImage {

    private const val FILE_NAME = "bg_custom.jpg"
    private const val KEY_PATH = "bg_custom_path"

    var path: String? by mutableStateOf(null)
        private set

    var bitmap: ImageBitmap? by mutableStateOf(null)
        private set

    fun load(ctx: Context) {
        path = ctx.getSharedPreferences("k2_settings", Context.MODE_PRIVATE)
            .getString(KEY_PATH, null)
    }

    /** 从系统相册选图（SAF）：复制到私有目录 → 降采样 → 缓存。 */
    suspend fun setFromUri(ctx: Context, uri: android.net.Uri) {
        withContext(Dispatchers.IO) {
            val dst = java.io.File(ctx.filesDir, FILE_NAME)
            runCatching {
                ctx.contentResolver.openInputStream(uri)?.use { input ->
                    dst.outputStream().use { input.copyTo(it) }
                }
            }.getOrElse { return@withContext }
            decodeScaled(dst)
            ctx.getSharedPreferences("k2_settings", Context.MODE_PRIVATE)
                .edit().putString(KEY_PATH, dst.absolutePath).apply()
            path = dst.absolutePath
        }
    }

    suspend fun clear(ctx: Context) {
        withContext(Dispatchers.IO) {
            runCatching { java.io.File(ctx.filesDir, FILE_NAME).delete() }
            bitmap = null
            path = null
            ctx.getSharedPreferences("k2_settings", Context.MODE_PRIVATE)
                .edit().remove(KEY_PATH).apply()
        }
    }

    /** 首次进入时若已有图片则解码。 */
    suspend fun ensureDecoded(ctx: Context) {
        val p = path ?: return
        if (bitmap != null) return
        decodeScaled(java.io.File(p))
    }

    private suspend fun decodeScaled(file: java.io.File) = withContext(Dispatchers.IO) {
        if (!file.exists()) return@withContext
        runCatching {
            val opts = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(file.absolutePath, opts)
            val target = 1440
            var sample = 1
            while (opts.outWidth / (sample * 2) >= target) sample *= 2
            val real = BitmapFactory.Options().apply { inSampleSize = sample }
            BitmapFactory.decodeFile(file.absolutePath, real)?.asImageBitmap()
        }.onSuccess { bmp ->
            if (bmp != null) bitmap = bmp
        }
    }
}
