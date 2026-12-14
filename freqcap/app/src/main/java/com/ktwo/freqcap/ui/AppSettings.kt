package com.ktwo.freqcap.ui

import android.content.Context
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.graphics.Color
import top.yukonga.miuix.kmp.theme.MiuixTheme
import androidx.compose.ui.graphics.luminance

/** 应用本地设置：深色模式 / 主色 / 外观和日志偏好，持久化到 App 私有 SharedPreferences。 */
object AppSettings {

    private const val PREF = "k2_settings"
    private const val KEY_DARK = "dark_mode"      // 0 跟随系统 / 1 浅色 / 2 深色
    private const val KEY_ACCENT = "accent"       // 主色索引
    private const val KEY_GLASS = "glass"         // 液态玻璃开关
    private const val KEY_MONET = "monet"         // 跟随系统壁纸取色
    private const val KEY_SW = "switch_enabled"   // 各功能开关
    private const val KEY_HIDE_RECENTS = "hide_recent_task_card"
    private const val KEY_DISABLE_SPLASH_ADS = "disable_splash_ads"

    var darkMode: Int by mutableStateOf(0)
    var accentIndex: Int by mutableStateOf(0)
    var glassOn: Boolean by mutableStateOf(true)
    var monetOn: Boolean by mutableStateOf(false)
    var hideRecentTaskCard: Boolean by mutableStateOf(false)
        private set
    var splashAdsDisabled: Boolean by mutableStateOf(false)
        private set

    /** 应用本地功能开关，不控制模块限频模式。 */
    var swAutoRefresh: Boolean by mutableStateOf(true)
    var swGlass: Boolean by mutableStateOf(true)
    var swBgBlobs: Boolean by mutableStateOf(true)

    /** 可选主色（名称 + 浅色/深色主色值）。 */
    val accents = listOf(
        "MIUI 蓝" to listOf(0xFF3482FF, 0xFF277AF7),
        "靛蓝" to listOf(0xFF2563EB, 0xFF3B82F6),
        "紫罗兰" to listOf(0xFF7C3AED, 0xFF8B5CF6),
        "翠青" to listOf(0xFF059669, 0xFF10B981),
        "琥珀" to listOf(0xFFD97706, 0xFFF59E0B),
        "胭脂" to listOf(0xFFDC2626, 0xFFEF4444),
    )

    fun load(ctx: Context) {
        val p = ctx.getSharedPreferences(PREF, Context.MODE_PRIVATE)
        darkMode = p.getInt(KEY_DARK, 0)
        accentIndex = p.getInt(KEY_ACCENT, 0)
        glassOn = p.getBoolean(KEY_GLASS, true)
        monetOn = p.getBoolean(KEY_MONET, false)
        swAutoRefresh = p.getBoolean("${KEY_SW}_auto_refresh", true)
        swGlass = p.getBoolean("${KEY_SW}_glass", true)
        swBgBlobs = p.getBoolean("${KEY_SW}_blobs", true)
        hideRecentTaskCard = p.getBoolean(KEY_HIDE_RECENTS, false)
        splashAdsDisabled = p.getBoolean(KEY_DISABLE_SPLASH_ADS, false)
    }

    internal fun setSplashAdsDisabled(ctx: Context, disabled: Boolean) {
        save(ctx, KEY_DISABLE_SPLASH_ADS, disabled)
        splashAdsDisabled = disabled
    }

    internal fun setHideRecentTaskCard(ctx: Context, hidden: Boolean) {
        save(ctx, KEY_HIDE_RECENTS, hidden)
        hideRecentTaskCard = hidden
    }

    private fun save(ctx: Context, key: String, value: Any) {
        val e = ctx.getSharedPreferences(PREF, Context.MODE_PRIVATE).edit()
        when (value) {
            is Int -> e.putInt(key, value)
            is Boolean -> e.putBoolean(key, value)
            is String -> e.putString(key, value)
        }
        e.apply()
    }

    fun setDarkMode(ctx: Context, v: Int) {
        darkMode = v
        save(ctx, KEY_DARK, v)
    }

    fun setAccent(ctx: Context, v: Int) {
        accentIndex = v
        save(ctx, KEY_ACCENT, v)
    }

    fun setGlass(ctx: Context, v: Boolean) {
        glassOn = v
        save(ctx, KEY_GLASS, v)
    }

    fun setMonet(ctx: Context, v: Boolean) {
        monetOn = v
        save(ctx, KEY_MONET, v)
    }

    fun setSwitch(ctx: Context, name: String, v: Boolean) {
        when (name) {
            "auto_refresh" -> swAutoRefresh = v
            "glass" -> swGlass = v
            "blobs" -> swBgBlobs = v
        }
        save(ctx, "${KEY_SW}_$name", v)
    }

    /** 当前主色（浅色 / 深色两套，由 MiuiX 主题决定用哪套）。 */
    fun accentLight(): Color = Color(accents[accentIndex.coerceIn(accents.indices)].second[0])
    fun accentDark(): Color = Color(accents[accentIndex.coerceIn(accents.indices)].second[1])

    /** 设置页展示用的主色（按当前主题明暗由调用方决定）。 */
    fun accent(): Color = accentLight()

    @androidx.compose.runtime.Composable
    fun accentForTheme(): Color {
        val dark = MiuixTheme.colorScheme.background.luminance() <= 0.5f
        return if (dark) accentDark() else accentLight()
    }
}

/** 深色模式显示名。 */
fun darkModeLabel(v: Int): String = when (v) {
    0 -> "跟随系统"
    1 -> "浅色"
    else -> "深色"
}
