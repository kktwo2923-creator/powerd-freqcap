package com.ktwo.freqcap.ui

import android.graphics.BitmapFactory
import android.util.Base64
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.ktwo.freqcap.data.Api
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withContext

/** 应用图标缓存：api.sh app_icon 返回 data URI，解码成本地位图并按包名缓存。 */
object IconStore {
    private val mem = HashMap<String, ImageBitmap?>()
    private val missing = HashSet<String>()
    private val gate = kotlinx.coroutines.sync.Semaphore(2)

    suspend fun get(pkg: String): ImageBitmap? = withContext(Dispatchers.IO) {
        synchronized(mem) {
            if (mem.containsKey(pkg)) return@withContext mem[pkg]
            if (missing.contains(pkg)) return@withContext null
        }
        gate.withPermit {
            val uri = runCatching { Api.appIcon(pkg) }.getOrDefault("")
            val bmp = decodeDataUri(uri)
            synchronized(mem) {
                if (bmp == null) missing.add(pkg)
                mem[pkg] = bmp
            }
            bmp
        }
    }

    fun known(pkg: String): ImageBitmap? = mem[pkg]

    fun decodeDataUri(uri: String): ImageBitmap? {
        if (uri.isBlank()) return null
        val comma = uri.indexOf(',')
        if (comma < 0) return null
        val head = uri.substring(0, comma)
        if (!head.contains("base64")) return null
        return try {
            val bytes = Base64.decode(uri.substring(comma + 1), Base64.DEFAULT)
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size)?.asImageBitmap()
        } catch (e: Exception) {
            null
        }
    }
}

/** 应用图标：优先真实图标，取不到时用首字母渐变块。 */
@Composable
fun AppIcon(pkg: String, label: String, size: Dp = 44.dp, radius: Int = 12) {
    var bmp by remember(pkg) { mutableStateOf(IconStore.known(pkg)) }
    LaunchedEffect(pkg) {
        if (bmp == null) bmp = IconStore.get(pkg)
    }
    val b = bmp
    if (b != null) {
        Image(
            bitmap = b,
            contentDescription = null,
            contentScale = ContentScale.Crop,
            modifier = Modifier.size(size).clip(RoundedCornerShape(radius.dp)),
        )
    } else {
        GradientIconBox(
            size = size.value.toInt(),
            radius = radius,
            letter = (label.ifBlank { pkg }).trim().take(1).uppercase(),
        )
    }
}
