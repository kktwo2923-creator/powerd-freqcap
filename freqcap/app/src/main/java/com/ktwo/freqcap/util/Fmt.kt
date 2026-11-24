package com.ktwo.freqcap.util

import com.ktwo.freqcap.data.CpuCluster
import com.ktwo.freqcap.data.GpuInfo
import kotlin.math.max
import kotlin.math.roundToInt

/** 频率与文案格式化：与 WebUI 完全一致。 */
object Fmt {

    /** CPU 用：输入 kHz。 */
    fun freqTextKhz(khz: Long): String = when {
        khz <= 0L -> ""
        khz >= 1_000_000L -> String.format("%.2f GHz", khz / 1e6)
        else -> "${(khz / 1000.0).roundToInt()} MHz"
    }

    /** GPU 用：输入 Hz。 */
    fun freqTextHz(hz: Long): String = when {
        hz <= 0L -> ""
        hz >= 1_000_000_000L -> String.format("%.2f GHz", hz / 1e9)
        else -> "${(hz / 1e6).roundToInt()} MHz"
    }

    /** 频点吸附：取不超过 cap 的最大频点；没有则用 cap。 */
    fun snap(freqs: List<Long>, cap: Long): Long {
        var best: Long? = null
        for (f in freqs) if (f <= cap && (best == null || f > best!!)) best = f
        return best ?: cap
    }

    fun capKhz(maxKhz: Long, pct: Int): Long = maxKhz * pct / 100

    fun capHz(maxHz: Long, pct: Int): Long = maxHz * pct / 100

    /** 簇 key → 中文标签。 */
    fun clusterLabel(key: String): String = when (key) {
        "big" -> "大核封顶"
        "mid2" -> "次大核封顶"
        "mid" -> "中核封顶"
        "little" -> "小核封顶"
        else -> "核心封顶"
    }

    fun clusterConfKey(key: String): String = when (key) {
        "big" -> "CPU_PCT_BIG"
        "mid2" -> "CPU_PCT_MID2"
        "mid" -> "CPU_PCT_MID"
        "little" -> "CPU_PCT_LITTLE"
        else -> "CPU_PCT_MID"
    }

    /** 场景提示行：Cluster1: 0.88  Cluster2: 0.88 GHz */
    fun sceneLine(cpus: List<CpuCluster>, pct: Int, bigOffset: Int): String {
        if (cpus.isEmpty()) return "—"
        val parts = cpus.map { c ->
            val p = if (c.key == "big") max(20, pct - bigOffset) else pct
            var cap = c.maxKhz * p / 100
            if (c.pct > 0) cap = minOf(cap, c.maxKhz * c.pct / 100)
            val snapped = snap(c.freqs, cap)
            val name = if (c.idx > 0) "Cluster${c.idx}" else fallbackClusterName(c.key)
            String.format("%s: %.2f", name, snapped / 1e6)
        }
        return parts.joinToString("  ") + " GHz"
    }

    private fun fallbackClusterName(key: String): String = when (key) {
        "big" -> "大核"
        "little" -> "小核"
        "mid" -> "中核"
        "mid2" -> "次大"
        else -> "核心"
    }

    /** GPU 提示：最高 1.20 GHz（配置指定） */
    fun gpuHint(gpu: GpuInfo): String {
        val base = "最高 " + freqTextHz(gpu.maxHz)
        return if (gpu.maxSrc == "conf") "$base（配置指定）" else base
    }

    /** 调速器参数值格式化。 */
    fun govValue(v: Long, unit: String): String = when (unit) {
        "us" -> if (v >= 1000) {
            val ms = v / 1000.0
            (if (v % 1000L == 0L) String.format("%.0f", ms) else String.format("%.1f", ms)) + " ms"
        } else "$v us"
        "Hz" -> String.format("%.2f GHz", v / 1e6)
        "bool" -> if (v == 1L) "开" else "关"
        "-", "" -> v.toString()
        else -> "$v $unit"
    }

    /** 顶栏徽标文案。 */
    fun badgeText(s: com.ktwo.freqcap.data.Status?): String = when {
        s == null -> "连接中…"
        !s.alive -> "未运行"
        s.paused -> "已暂停"
        s.state == "game" -> "游戏中 · 已解锁"
        else -> "工作中 · 限频中"
    }

    /** 首页卡片右上角标签文案。 */
    fun stateTagText(s: com.ktwo.freqcap.data.Status?): String = when {
        s == null -> "未知"
        !s.alive -> "未运行"
        s.paused -> "已暂停"
        s.state == "game" -> "游戏中 · 已解锁"
        else -> "常态 · 限频中"
    }

    /** 首页「当前状态」格。 */
    fun currentStateText(s: com.ktwo.freqcap.data.Status?): String = when {
        s == null -> "—"
        !s.alive -> "未运行"
        s.paused -> "已暂停"
        s.state == "game" -> "游戏 · " + s.gamePkg.ifEmpty { "—" }
        else -> "日用" + sceneSuffix(s.scene)
    }

    fun sceneSuffix(scene: String): String = when (scene) {
        "static" -> " · 息屏"
        "media" -> " · 视频"
        "music" -> " · 音乐"
        "social" -> " · 社交"
        "reading" -> " · 阅读"
        "navigation" -> " · 导航"
        "camera" -> " · 相机"
        else -> ""
    }

    /** 版本号显示：v1.2.5 / 1.2.5 → v1.2.5 */
    fun versionText(v: String): String {
        if (v.isEmpty()) return "—"
        val body = v.trim().replaceFirst(Regex("^[vV]"), "")
        return "v$body"
    }

    fun hhmm(): String {
        val now = java.util.Calendar.getInstance()
        return String.format(
            "%02d:%02d",
            now.get(java.util.Calendar.HOUR_OF_DAY),
            now.get(java.util.Calendar.MINUTE)
        )
    }
}
