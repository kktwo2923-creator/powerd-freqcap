package com.ktwo.freqcap.util

import com.ktwo.freqcap.data.CpuCapState
import com.ktwo.freqcap.data.CpuCluster
import com.ktwo.freqcap.data.ForegroundSource
import com.ktwo.freqcap.data.Freshness
import com.ktwo.freqcap.data.GpuState
import com.ktwo.freqcap.data.LimitMode
import com.ktwo.freqcap.data.RuntimeSample
import com.ktwo.freqcap.data.Status
import com.ktwo.freqcap.data.TelemetrySnapshot
import com.ktwo.freqcap.data.WaltState
import com.ktwo.freqcap.data.WaltReason
import kotlin.math.roundToInt

/** 原生页面使用的频率单位和状态文案。 */
object Fmt {

    fun freqTextHz(hz: Long): String = when {
        hz <= 0L -> ""
        hz % 1_000_000 == 0L -> "${hz / 1_000_000} MHz"
        else -> String.format(java.util.Locale.ROOT, "%.2f MHz", hz / 1e6)
    }

    /** CPU 用：输入 kHz。 */
    fun freqTextKhz(khz: Long): String = when {
        khz <= 0L -> ""
        khz >= 1_000_000L -> String.format("%.2f GHz", khz / 1e6)
        else -> "${(khz / 1000.0).roundToInt()} MHz"
    }

    /** 兼容旧百分比场景配置：先计算目标，再按可用频点向下吸附。 */
    fun sceneCapKhz(cpu: CpuCluster, cpuPct: Int, multiplier: Int): Long {
        val freqs = cpu.freqs.filter { it > 0L }
        val max = freqs.maxOrNull() ?: cpu.maxKhz
        val target = max * (cpuPct * multiplier / 100).coerceIn(1, 100) / 100
        return freqs.filter { it <= target }.maxOrNull() ?: freqs.minOrNull() ?: target
    }

    /** 将用户输入的真实 CPU kHz 吸附到不高于目标的可用频点；0 表示自动回退。 */
    fun sceneFrequencyKhz(cpu: CpuCluster, requestedKhz: Long): Long {
        if (requestedKhz <= 0L) return 0L
        val highest = cpu.ceilingKhz
        if (highest <= 0L) return 0L
        if (requestedKhz >= highest) return highest
        val freqs = cpu.freqs.filter { it > 0L }
        return freqs.filter { it <= requestedKhz }.maxOrNull() ?: freqs.minOrNull() ?: requestedKhz
    }

    /** Percentages are informational: save the exact integer, never a rounded percent. */
    fun sceneLabel(frequency: Long, highest: Long, gpu: Boolean = false): String {
        if (frequency <= 0L || highest <= 0L) return "无可用档位"
        val mhz = java.math.BigDecimal.valueOf(frequency, if (gpu) 6 else 3).stripTrailingZeros().toPlainString()
        val pct = if (frequency == highest) "100" else
            java.math.BigDecimal.valueOf(frequency).movePointRight(2)
                .divide(java.math.BigDecimal.valueOf(highest), 1, java.math.RoundingMode.DOWN)
                .stripTrailingZeros().toPlainString()
        return "$mhz MHz · $pct%"
    }

    /** 将用户输入的真实 GPU Hz 吸附到不高于目标的可用频点；0 表示自动回退。 */
    fun sceneFrequencyHz(frequenciesHz: List<Long>, requestedHz: Long): Long {
        if (requestedHz <= 0L) return 0L
        return frequenciesHz.filter { it in 1L..requestedHz }.maxOrNull() ?: 0L
    }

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

    /** UI 名称独立于 LIMIT_MODE 与运行状态使用的协议值。 */
    fun modeText(mode: LimitMode?): String = when (mode) {
        LimitMode.Basic -> "限频"
        LimitMode.Advanced -> "智能"
        LimitMode.Off -> "关闭限频"
        null -> "未知"
    }

    fun badgeText(sample: TelemetrySnapshot): String = when {
        sample.freshness == Freshness.Stale -> "数据过期"
        sample.runtimeSample == RuntimeSample.Waiting -> "等待守护采样"
        sample.runtimeSample == RuntimeSample.Stopped ->
            if (sample.runtimeMode == LimitMode.Off) "限频已关闭" else "守护未运行"
        sample.liveStatus != null -> stateTagText(sample.liveStatus)
        sample.status == null -> "读取中…"
        else -> "状态未确认"
    }

    fun cpuCapText(state: CpuCapState): String = when (state) {
        CpuCapState.Active -> "模块上限已生效"
        CpuCapState.Pending -> "回读确认中"
        CpuCapState.Yielded -> "系统接管"
        CpuCapState.Floor -> "目标触及最低频，未施加"
        CpuCapState.Sufficient -> "系统上限已不高于目标"
        CpuCapState.Unavailable -> "节点读写未确认"
        CpuCapState.Idle -> "未施加额外上限"
        CpuCapState.Unknown -> "状态未确认"
    }

    fun stateTagText(s: Status?): String = when {
        s == null -> "未知"
        !s.alive -> "未运行"
        s.paused -> "已暂停"
        s.limitMode == LimitMode.Off -> "限频已关闭"
        s.state == "game" || s.scene == "game" -> "游戏 · 模块已让开"
        s.scene == "blacklist" -> "前台豁免 · 模块已让开"
        else -> "守护运行中"
    }

    fun screenText(screen: String?): String = when (screen) {
        "on" -> "亮屏"
        "off" -> "息屏"
        else -> "—"
    }

    fun sceneText(scene: String?): String = when (scene) {
        "basic" -> "普通应用"
        "interactive" -> "普通应用"
        "static" -> "息屏"
        "media" -> "视频"
        "music" -> "音乐"
        "social" -> "社交"
        "reading" -> "阅读"
        "navigation" -> "导航"
        "camera" -> "相机"
        "game" -> "游戏"
        "blacklist" -> "前台豁免"
        "unknown" -> "前台未知"
        else -> "—"
    }

    fun foregroundSourceText(source: ForegroundSource?): String = when (source) {
        ForegroundSource.Accessibility -> "动态智能限频 · 无障碍"
        ForegroundSource.TopAppCpuset -> "系统 top-app cpuset"
        ForegroundSource.Legacy -> "旧版兼容提示"
        ForegroundSource.None -> "暂无前台来源"
        else -> "未知"
    }

    fun waltText(status: Status?, freshness: Freshness): String = when {
        freshness == Freshness.Stale -> "未知（状态已过期）"
        freshness != Freshness.Fresh || status == null -> "尚未读取"
        !status.hasWaltStatus -> "模块未提供状态"
        else -> when (status.waltState) {
            WaltState.Active -> if (status.waltActiveClusters > 0) "已生效 · ${status.waltActiveClusters} 簇" else "已生效"
            WaltState.Idle -> "待机（当前未施加）"
            WaltState.Unsupported -> "本设备不支持"
            WaltState.Unavailable -> "当前不可用"
            WaltState.Disabled -> "已禁用"
            WaltState.Yielded -> "已向系统让步"
            WaltState.Pending -> "等待确认"
            WaltState.Stopped -> "守护已停止"
            WaltState.Unknown -> "未知"
        }
    }

    fun waltReasonText(status: Status?, freshness: Freshness): String? {
        if (freshness != Freshness.Fresh || status?.waltSupported != true) return null
        return when (status.waltReason) {
            WaltReason.SceneExempt -> "游戏或忽略应用已交还系统"
            WaltReason.CpuSettling -> "CPU 上限正在确认"
            WaltReason.CpuExternal -> "CPU 上限由外部控制"
            WaltReason.CpuFloor -> "CPU 目标触及最低频，不锁频"
            WaltReason.CpuSufficient -> "系统现有 CPU 上限已不高于目标"
            WaltReason.Governor -> "当前未使用 WALT 调速器"
            WaltReason.Topology -> "WALT 与 CPU 簇映射不匹配"
            WaltReason.NodeIo -> "WALT 节点读写未确认"
            WaltReason.NoCpuCap -> "模块当前未持有 CPU 上限"
            WaltReason.CpuIo -> "CPU 上限读写未确认"
            WaltReason.NodeExternal -> "WALT 上限由外部控制"
            WaltReason.WaltSufficient -> "系统现有 WALT 上限已不高于目标"
            WaltReason.None, WaltReason.Unknown -> null
        }
    }

    fun gpuText(status: Status?): String = when (status?.gpuState) {
        GpuState.Active -> "已生效"
        GpuState.Disabled -> "已关闭"
        GpuState.Idle -> if (status.scene in setOf("game", "blacklist")) "已交还系统" else "未施加额外上限"
        GpuState.Yielded -> "系统接管"
        GpuState.Floor -> "目标触及最低频，未限频"
        GpuState.Pending -> "等待确认"
        GpuState.Unavailable -> "当前不可用"
        GpuState.Unsupported -> "设备不支持上限"
        GpuState.Stopped -> "守护未运行"
        GpuState.Unknown, null -> "未知"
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
