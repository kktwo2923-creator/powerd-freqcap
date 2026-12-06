package com.ktwo.freqcap.ui

import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.drawable.Drawable
import android.os.SystemClock
import android.util.Base64
import android.util.LruCache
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
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.core.graphics.drawable.toBitmap
import com.ktwo.freqcap.data.Api
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withContext
import kotlin.math.roundToInt

private object IconStore {
    private const val ICON_PX = 144
    private const val MAX_URI_CHARS = 512 * 1024
    private const val HIT_TTL_MS = 10 * 60_000L
    private const val MISS_TTL_MS = 45_000L

    private data class Cached(val bitmap: ImageBitmap?, val expiresAt: Long)

    // Each bitmap is at most ICON_PX square (~10 MiB for a full cache).
    private val cache = LruCache<String, Cached>(128)
    private val locks = Array(32) { Mutex() }
    private val localGate = Semaphore(4)
    private val rootGate = Semaphore(1)

    private fun cached(pkg: String): Cached? =
        cache.get(pkg)?.takeIf { SystemClock.elapsedRealtime() < it.expiresAt }

    fun known(pkg: String): ImageBitmap? = cached(pkg)?.bitmap

    suspend fun get(pm: PackageManager, pkg: String): ImageBitmap? = withContext(Dispatchers.IO) {
        cached(pkg)?.let { return@withContext it.bitmap }
        locks[(pkg.hashCode() and Int.MAX_VALUE) % locks.size].withLock {
            cached(pkg)?.let { return@withLock it.bitmap }
            var localFailed = false
            val local = try {
                localGate.withPermit { loadLocal(pm, pkg) }
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                localFailed = true
                null
            }
            if (local != null) return@withLock save(pkg, local, HIT_TTL_MS)

            // Cross-profile or ROM-filtered packages may only be visible to the module.
            val uri = try {
                rootGate.withPermit { Api.appIcon(pkg) }
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                // An old/unavailable module or a transient command failure is not a cacheable miss.
                return@withLock null
            }
            if (uri.isBlank()) {
                if (!localFailed) save(pkg, null, MISS_TTL_MS)
                return@withLock null
            }
            decodeDataUri(uri)?.let { save(pkg, it, HIT_TTL_MS) }
        }
    }

    private fun save(pkg: String, bitmap: ImageBitmap?, ttlMs: Long): ImageBitmap? {
        cache.put(pkg, Cached(bitmap, SystemClock.elapsedRealtime() + ttlMs))
        return bitmap
    }

    private fun loadLocal(pm: PackageManager, pkg: String): ImageBitmap? {
        val icon = try {
            pm.getApplicationIcon(pkg)
        } catch (_: PackageManager.NameNotFoundException) {
            return null
        }
        // PackageManager substitutes the generic Android icon for missing resources.
        val realIcon = icon.takeUnless { pm.isDefaultApplicationIcon(it) } ?: run {
            val component = pm.getLaunchIntentForPackage(pkg)?.component ?: return null
            val launcherIcon = try {
                pm.getActivityIcon(component)
            } catch (_: PackageManager.NameNotFoundException) {
                return null
            }
            launcherIcon.takeUnless { pm.isDefaultApplicationIcon(it) } ?: return null
        }
        return render(realIcon)
    }

    private fun render(drawable: Drawable): ImageBitmap {
        val (width, height) = fittedSize(drawable.intrinsicWidth, drawable.intrinsicHeight)
        // Drawables can be XML vectors or AdaptiveIconDrawable, not just BitmapDrawable.
        return drawable.toBitmap(width, height, Bitmap.Config.ARGB_8888).asImageBitmap()
    }

    private fun fittedSize(width: Int, height: Int): Pair<Int, Int> {
        if (width <= 0 || height <= 0) return ICON_PX to ICON_PX
        val scale = ICON_PX.toDouble() / maxOf(width, height)
        return (width * scale).roundToInt().coerceAtLeast(1) to
            (height * scale).roundToInt().coerceAtLeast(1)
    }

    private fun decodeDataUri(uri: String): ImageBitmap? {
        if (uri.length > MAX_URI_CHARS) return null
        val comma = uri.indexOf(',')
        if (comma < 0) return null
        val type = uri.substring(0, comma).lowercase()
        if (type !in setOf("data:image/png;base64", "data:image/webp;base64", "data:image/jpeg;base64")) return null
        return try {
            val bytes = Base64.decode(uri.substring(comma + 1), Base64.DEFAULT)
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
            if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return null
            var sample = 1
            while (maxOf(bounds.outWidth, bounds.outHeight) / sample > ICON_PX * 2) sample *= 2
            val options = BitmapFactory.Options().apply {
                inSampleSize = sample
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            val decoded = BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options) ?: return null
            val (width, height) = fittedSize(decoded.width, decoded.height)
            Bitmap.createScaledBitmap(decoded, width, height, true).asImageBitmap()
        } catch (_: Exception) {
            null
        }
    }
}

/** Real icon for a composed app row, with a stable footprint while loading or unavailable. */
@Composable
fun AppIcon(pkg: String, label: String, size: Dp = 44.dp, radius: Int = 12) {
    val pm = LocalContext.current.packageManager
    var bmp by remember(pm, pkg) { mutableStateOf(IconStore.known(pkg)) }
    LaunchedEffect(pm, pkg) {
        if (bmp == null) bmp = IconStore.get(pm, pkg)
    }
    val b = bmp
    if (b != null) {
        Image(
            bitmap = b,
            contentDescription = null,
            contentScale = ContentScale.Fit,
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
