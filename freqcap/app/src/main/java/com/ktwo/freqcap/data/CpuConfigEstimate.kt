package com.ktwo.freqcap.data

/** 首页用同一行分别表示保存的配置、核心目标及节点实测；空值表示未知。 */
data class CpuOverviewRow(
    val pol: String,
    val configuredKhz: Long?,
    val configuredPct: Int?,
    val configuredFromCore: Boolean,
    val sceneTargetKhz: Long?,
    val nodeMaxKhz: Long?,
    val currentKhz: Long?,
    val capState: CpuCapState?,
)

/** 仅预估已保存的基础 CPU 上限，不叠加场景实际频率目标，也不代表节点读回值。 */
object CpuConfigEstimate {
    private val keys = mapOf(
        "little" to "CPU_PCT_LITTLE",
        "mid" to "CPU_PCT_MID",
        "mid2" to "CPU_PCT_MID2",
        "big" to "CPU_PCT_BIG",
    )

    fun percent(cluster: CpuCluster?, saved: Map<String, String>): Int? {
        val key = keys[cluster?.key] ?: return null
        return saved[key]?.trim()?.toIntOrNull()?.takeIf { it in 1..100 }
    }

    /** 和核心一致：最高可用频点 × 配置百分比，取不超过它的最高频点；低于最低档则取最低档。
     * 拓扑/配置/频点缺失时返回 null，不把原始百分比或其他簇的配置当成已知频率。
     */
    fun capKhz(cluster: CpuCluster?, saved: Map<String, String>): Long? {
        val pct = percent(cluster, saved) ?: return null
        val freqs = cluster?.freqs?.filter { it > 0L }.orEmpty()
        val max = freqs.maxOrNull() ?: return null
        val target = max * pct / 100
        return freqs.filter { it <= target }.maxOrNull() ?: freqs.minOrNull()
    }

    /** 严格通过 [TelemetrySnapshot.liveStatus] 读取实时列；停止/等待/过期均不显示旧节点值。 */
    fun overview(saved: Map<String, String>, clusters: Clusters?, telemetry: TelemetrySnapshot): List<CpuOverviewRow> {
        val topology = clusters?.cpu.orEmpty().filter { it.pol.isNotBlank() }.distinctBy { it.pol }
            .associateBy { it.pol }
        val live = telemetry.liveStatus?.cpu.orEmpty().associateBy { it.pol }
        return (topology.keys + live.keys).distinct().map { pol ->
            val cluster = topology[pol]
            val sample = live[pol]
            val estimate = capKhz(cluster, saved)
            val reported = sample?.configuredKhz?.takeIf { it > 0L }
            CpuOverviewRow(
                pol = pol,
                configuredKhz = estimate ?: reported,
                configuredPct = percent(cluster, saved).takeIf { estimate != null },
                configuredFromCore = estimate == null && reported != null,
                sceneTargetKhz = sample?.targetKhz?.takeIf { it > 0L },
                nodeMaxKhz = sample?.maxKhz?.takeIf { it > 0L },
                currentKhz = sample?.currentKhz?.takeIf { it > 0L },
                capState = sample?.capState,
            )
        }
    }
}
