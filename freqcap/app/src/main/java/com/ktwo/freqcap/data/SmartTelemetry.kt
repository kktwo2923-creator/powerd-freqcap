package com.ktwo.freqcap.data

import org.json.JSONObject

enum class SmartStage(val wire: String, val label: String) {
    Waiting("waiting", "等待采样"), DeepIdle("deep_idle", "深度空闲"),
    LightIdle("light_idle", "轻载"), Moderate("moderate", "中载"), Heavy("heavy", "重载"),
    Sustained("sustained", "热保护"), Gaming("gaming", "游戏 · 系统接管"), Exempt("exempt", "豁免 · 系统接管");
}

data class SmartTelemetry(
    val stage: SmartStage,
    val cpuAveragePct: Int?, val cpuPeakPct: Int?, val gpuPct: Int?,
    val socMilliC: Int?, val skinMilliC: Int?,
    val learningEnabled: Boolean?, val alpha: Int?, val confidence: Int?, val learnedBucket: Int?,
    val reducedPolicies: Int?,
) {
    companion object {
        fun read(o: JSONObject, mode: LimitMode?, scene: String, foreground: String): SmartTelemetry? {
            if (mode != LimitMode.Advanced) return null
            val raw = SmartStage.entries.firstOrNull { it.wire == o.optString("smart_state") } ?: return null
            // 1408 reported 'exempt' for missing foreground even though system did not take over.
            val stage = if (raw == SmartStage.Exempt && (scene == "unknown" || foreground.isBlank()) && scene != "blacklist")
                SmartStage.Waiting else raw
            fun value(key: String, range: IntRange) = (o.opt(key) as? Number)?.toString()?.toIntOrNull()?.takeIf { it in range }
            val alpha = value("smart_alpha", 0..1000)
            val confidence = value("smart_confidence", 0..1000)
            return SmartTelemetry(stage,
                value("smart_cpu_pct", 0..100), value("smart_cpu_peak_pct", 0..100), value("smart_gpu_pct", 0..100),
                value("smart_soc_mc", 1000..140000), value("smart_skin_mc", 1000..69999),
                value("smart_learning", 0..1)?.let { it == 1 }, alpha, confidence, value("smart_bucket", 0..11),
                value("smart_reduced_policies", 0..8))
        }
    }
}
