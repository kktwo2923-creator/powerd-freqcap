package com.ktwo.freqcap.data

import org.json.JSONArray
import org.json.JSONObject

/** Unknown：没有可计时的样本；Fresh/Stale：按生产者采样时间判定。 */
enum class Freshness { Unknown, Fresh, Stale }

object StatusFreshness {
    const val MIN_WINDOW_MS = 12_000L
    private const val GRACE_SEC = 5

    fun windowMs(intervalSec: Int?): Long = intervalSec?.takeIf { it in 1..60 }
        ?.let { maxOf(MIN_WINDOW_MS, (it + GRACE_SEC) * 1000L) } ?: MIN_WINDOW_MS

    fun ageMs(nowMs: Long, sampledAtMs: Long): Long? =
        if (sampledAtMs in 1L..nowMs) nowMs - sampledAtMs else null

    fun of(nowMs: Long, sampledAtMs: Long, maxAgeMs: Long = MIN_WINDOW_MS): Freshness =
        ageMs(nowMs, sampledAtMs)?.let { if (it <= maxAgeMs) Freshness.Fresh else Freshness.Stale }
            ?: Freshness.Unknown
}

enum class RuntimeSample(val wireValue: String) {
    Current("current"), Waiting("waiting"), Stopped("stopped"), Unknown("");

    companion object {
        fun fromWire(value: String): RuntimeSample = entries.firstOrNull { it.wireValue == value } ?: Unknown
    }
}

enum class CpuCapState(val wireValue: String) {
    Active("active"), Pending("pending"), Yielded("yielded"), Floor("floor"), Sufficient("sufficient"),
    Unavailable("unavailable"), Idle("idle"), Unknown("");

    companion object {
        fun fromWire(value: String): CpuCapState = entries.firstOrNull { it.wireValue == value } ?: Unknown
    }
}

data class CpuSample(
    val pol: String,
    val currentKhz: Long,
    val maxKhz: Long,
    val targetKhz: Long,
    val capState: CpuCapState,
    /** 核心可选回报的基础配置上限；旧模块缺省为 0，不代表实时节点上限。 */
    val configuredKhz: Long = 0L,
)

/** 原始状态和同一次评估的时间结果。实时消费者只能使用 [liveStatus]。 */
data class TelemetrySnapshot(
    val status: Status? = null,
    val runtimeSample: RuntimeSample = RuntimeSample.Unknown,
    val freshness: Freshness = Freshness.Unknown,
    val ageMs: Long? = null,
    val configuredMode: LimitMode? = null,
) {
    val liveStatus: Status? get() = status.takeIf {
        runtimeSample == RuntimeSample.Current && freshness == Freshness.Fresh
    }
    val ageSec: Long? get() = ageMs?.div(1000L)
    val runtimeMode: LimitMode? get() = liveStatus?.limitMode
        ?: LimitMode.Off.takeIf { runtimeSample == RuntimeSample.Stopped && configuredMode == LimitMode.Off }
    val statusOk: Boolean get() = liveStatus?.let {
        !it.paused && (it.limitMode == LimitMode.Basic || it.limitMode == LimitMode.Advanced)
    } == true
}

/** 仅根据核心样本和对应的设备时钟评估，不使用 shell 读取时间、墙钟或 Android API。 */
fun evaluateTelemetry(
    status: Status?,
    elapsedRealtimeMs: Long,
    uptimeMs: Long,
    configuredIntervalSec: Int? = null,
    configuredMode: LimitMode? = null,
): TelemetrySnapshot {
    val savedMode = status?.configuredMode ?: configuredMode
    if (status == null) return TelemetrySnapshot(configuredMode = savedMode)

    val runtime = when (status.statusSchema) {
        2 -> when {
            status.hasAlive && status.runtimeSample == RuntimeSample.Stopped && !status.alive -> RuntimeSample.Stopped
            status.hasAlive && status.alive && status.runtimeSample != RuntimeSample.Stopped -> status.runtimeSample
            else -> RuntimeSample.Unknown
        }
        null -> when {
            // 不把丢失 schema 的新版 JSON 降级为旧时钟和旧进程身份规则。
            status.runtimeSample != RuntimeSample.Unknown || status.sampledAtBoottimeMs != 0L -> RuntimeSample.Unknown
            !status.hasAlive -> RuntimeSample.Unknown
            !status.alive -> RuntimeSample.Stopped
            status.state in setOf("running", "game") -> RuntimeSample.Current
            else -> RuntimeSample.Unknown
        }
        else -> RuntimeSample.Unknown
    }
    if (runtime != RuntimeSample.Current) return TelemetrySnapshot(status, runtime, configuredMode = savedMode)

    val nowMs = if (status.statusSchema == 2) elapsedRealtimeMs else uptimeMs
    val sampledAtMs = if (status.statusSchema == 2) status.sampledAtBoottimeMs else status.monotonicLastSeenMs
    val age = StatusFreshness.ageMs(nowMs, sampledAtMs)
        ?: return TelemetrySnapshot(status, configuredMode = savedMode)
    val interval = status.sampleIntervalSec ?: configuredIntervalSec.takeIf { status.statusSchema == null }
    val freshness = if (age <= StatusFreshness.windowMs(interval)) Freshness.Fresh else Freshness.Stale
    return TelemetrySnapshot(status, runtime, freshness, age, savedMode)
}

enum class LimitMode(val wireValue: String) {
    /** Scene-aware CPU ceiling, including saved per-app multipliers. */
    Basic("advanced"),
    /** Kin/ABS adaptive policy, bounded by the configured ceiling. */
    Advanced("smart"),
    Off("off");

    companion object {
        fun fromWire(value: String?): LimitMode? = when (value?.trim()) {
            "basic", "scene", "advanced" -> Basic
            "smart" -> Advanced
            "off" -> Off
            else -> null
        }
    }
}

enum class WaltState(val wireValue: String) {
    Active("active"), Idle("idle"), Unsupported("unsupported"), Unavailable("unavailable"),
    Disabled("disabled"), Yielded("yielded"), Pending("pending"), Stopped("stopped"), Unknown("");

    companion object {
        fun fromWire(value: String): WaltState = entries.firstOrNull { it.wireValue == value } ?: Unknown
    }
}

enum class WaltReason(val wireValue: String) {
    SceneExempt("scene_exempt"), CpuSettling("cpu_settling"), CpuExternal("cpu_external"),
    CpuFloor("cpu_floor"), CpuSufficient("cpu_sufficient"), Governor("governor"),
    Topology("topology"), NodeIo("node_io"), NoCpuCap("no_cpu_cap"), CpuIo("cpu_io"),
    NodeExternal("node_external"), WaltSufficient("walt_sufficient"), None("none"), Unknown("");

    companion object {
        fun fromWire(value: String): WaltReason = entries.firstOrNull { it.wireValue == value } ?: Unknown
    }
}

enum class GpuState(val wireValue: String) {
    Active("active"), Disabled("disabled"), Idle("idle"), Yielded("yielded"), Floor("floor"),
    Pending("pending"), Unavailable("unavailable"), Unsupported("unsupported"), Stopped("stopped"), Unknown("");

    companion object {
        fun fromWire(value: String): GpuState = entries.firstOrNull { it.wireValue == value } ?: Unknown
    }
}

enum class ForegroundSource(val wireValue: String) {
    Accessibility("freqcap_accessibility"), TopAppCpuset("top_app_cpuset"),
    Legacy("freqcap_legacy"), None(""), Unknown("?");

    companion object {
        fun fromWire(value: String): ForegroundSource = entries.firstOrNull { it.wireValue == value } ?: Unknown
    }
}

data class Status(
    val state: String,
    val alive: Boolean,
    val paused: Boolean,
    val pid: String,
    val gamePkg: String,
    val gpuResult: String,
    val lastSeen: String,
    val screen: String,
    val scene: String,
    val soc: String,
    val fg: String,
    val limitMode: LimitMode?,
    /** 守护报告的请求值，不等同于当前实际生效；接口缺该字段时为 null。 */
    val waltRequested: Boolean?,
    val waltState: WaltState,
    val fgSource: ForegroundSource,
    /** 用于区分旧底包未暴露字段与核心报告未知状态。 */
    val hasWaltStatus: Boolean,
    /** 后端状态序号（若提供 seq/stseq）；仅用于诊断，不参与新鲜度判定。 */
    val seq: Long = 0L,
    /** 后端可选诊断时间戳（若提供 ts/updated_at），不用于计算样本年龄。 */
    val ts: Long = 0L,
    /** 旧模块没有能力字段时保守隐藏 WALT，即使它上报了旧状态。 */
    val waltSupported: Boolean = false,
    val waltReason: WaltReason = WaltReason.Unknown,
    val waltActiveClusters: Int = 0,
    /** null 表示模块未提供 GPU 能力，不等同于明确报告不支持。 */
    val gpuSupported: Boolean? = null,
    val gpuRequested: Boolean? = null,
    val gpuState: GpuState = GpuState.Unknown,
    val gpuCurrentHz: Long = 0L,
    /** 节点实际读回的上限（0 = 未知），包括未施加 KTU 限频时的系统值。 */
    val gpuCapHz: Long = 0L,
    val statusSchema: Int? = null,
    val coreVersion: String? = null,
    val moduleVersionCode: Int? = null,
    /** 状态接口读取到的实际配置，与守护进程当前采用的 limitMode 分开。 */
    val configuredMode: LimitMode? = null,
    val runtimeSample: RuntimeSample = RuntimeSample.Unknown,
    val sampledAtBoottimeMs: Long = 0L,
    val sampleIntervalSec: Int? = null,
    val cpu: List<CpuSample> = emptyList(),
    /** 旧接口未报 alive 时不能将默认值 false 当成确认停止。 */
    val hasAlive: Boolean = true,
    /** 同一轮采样的智能读数；旧模块缺省为空。 */
    val smart: SmartTelemetry? = null,
    val energy: EnergyTelemetry? = null,
    val capScope: String? = null,
    val gpuTargetHz: Long = 0L,
) {
    val canConfigureWalt: Boolean get() = waltSupported && hasWaltStatus
    val monotonicLastSeenMs: Long get() = lastSeen.trim().toLongOrNull() ?: 0L

    companion object {
        fun parse(json: String): Status {
            val o = JSONObject(json.trim())
            val live = o.optString("alive").toIntOrNull()?.takeIf { it in 0..1 }
            val mode = LimitMode.fromWire(o.optString("limit_mode"))
            val scene = o.optString("scene", "")
            val foreground = o.optString("fg", "").takeUnless { it == "-" }.orEmpty()
            return Status(
                state = o.optString("state", "unknown"),
                alive = live == 1,
                paused = o.optInt("paused", 0) == 1,
                pid = o.optString("pid", ""),
                gamePkg = o.optString("game_pkg", ""),
                gpuResult = o.optString("gpu_result", ""),
                lastSeen = o.optString("last_seen", ""),
                screen = o.optString("screen", ""),
                scene = scene,
                soc = o.optString("soc", ""),
                fg = foreground,
                limitMode = mode,
                waltRequested = o.opt("walt_requested") as? Boolean,
                waltState = WaltState.fromWire(o.optString("walt_state")),
                fgSource = if (o.has("fg_src")) ForegroundSource.fromWire(o.optString("fg_src"))
                    else ForegroundSource.Unknown,
                hasWaltStatus = o.opt("walt_requested") is Boolean && o.opt("walt_state") is String,
                seq = firstPositive(o, "seq", "stseq"),
                ts = firstPositive(o, "ts", "updated_at", "updatedAt"),
                waltSupported = o.opt("walt_supported") == true,
                waltReason = WaltReason.fromWire(o.optString("walt_reason")),
                waltActiveClusters = o.optInt("walt_active_clusters").takeIf { it in 1..8 } ?: 0,
                gpuSupported = o.opt("gpu_supported") as? Boolean,
                gpuRequested = o.opt("gpu_requested") as? Boolean,
                gpuState = GpuState.fromWire(o.optString("gpu_state")),
                gpuCurrentHz = positiveFrequency(o.opt("gpu_current_hz")),
                gpuCapHz = positiveFrequency(o.opt("gpu_cap_hz")),
                statusSchema = if (o.has("status_schema")) o.optInt("status_schema", -1) else null,
                coreVersion = (o.opt("core_version") as? String)?.takeIf { it.isNotBlank() },
                moduleVersionCode = o.optInt("module_version_code").takeIf { it > 0 },
                configuredMode = LimitMode.fromWire(o.optString("configured_mode")),
                runtimeSample = RuntimeSample.fromWire(o.optString("runtime_sample")),
                sampledAtBoottimeMs = positiveFrequency(o.opt("sampled_at_boottime_ms")),
                sampleIntervalSec = o.optInt("sample_interval_sec").takeIf { it in 1..60 },
                cpu = parseCpu(o.optJSONArray("cpu")),
                hasAlive = live != null,
                smart = SmartTelemetry.read(o, mode, scene, foreground),
                energy = EnergyTelemetry.read(o, mode),
                capScope = o.optString("cap_scope").takeIf { it in setOf("app", "global", "scene", "none") },
                gpuTargetHz = positiveFrequency(o.opt("gpu_target_hz")),
            )
        }

        private val policyName = Regex("policy[0-9]+")

        private fun parseCpu(cpu: JSONArray?): List<CpuSample> = buildList {
            if (cpu != null) for (i in 0 until cpu.length()) {
                val row = cpu.optJSONObject(i) ?: continue
                val pol = row.optString("pol").takeIf(policyName::matches) ?: continue
                add(CpuSample(
                    pol = pol,
                    currentKhz = positiveFrequency(row.opt("current_khz")),
                    maxKhz = positiveFrequency(row.opt("max_khz")),
                    targetKhz = positiveFrequency(row.opt("target_khz")),
                    capState = CpuCapState.fromWire(row.optString("cap_state")),
                    configuredKhz = positiveFrequency(row.opt("configured_khz")),
                ))
            }
        }.distinctBy { it.pol }

        /** 依次尝试多个键，返回第一个 >0 的 long；兼容后端未来加字段。 */
        private fun firstPositive(o: JSONObject, vararg keys: String): Long {
            for (k in keys) {
                val v = o.optLong(k, 0L)
                if (v > 0L) return v
            }
            return 0L
        }
    }
}

data class CpuCluster(
    val pol: String,
    val idx: Int,
    val key: String,
    val cpus: String,
    val pct: Int,
    val maxKhz: Long,
    val freqs: List<Long>,
    /** cpuinfo_max_freq may include Boost bins outside the regular table. */
    val hardwareMaxKhz: Long = maxKhz,
) {
    val ceilingKhz: Long get() = maxOf(maxKhz, hardwareMaxKhz, freqs.maxOrNull() ?: 0L)
}

private fun positiveFrequency(value: Any?): Long =
    (value as? Number)?.toString()?.toLongOrNull()?.coerceAtLeast(0L) ?: 0L

internal data class GpuConfig(val enabled: Boolean, val pct: Int) {
    companion object {
        const val ENABLED_KEY = "GPU_CAP_ENABLED"
        const val PCT_KEY = "GPU_PCT"
        const val DEFAULT_PCT = 70
        val PCT_RANGE = 1..100

        fun defaultFor(key: String): String? = when (key) {
            ENABLED_KEY -> "0"
            PCT_KEY -> DEFAULT_PCT.toString()
            else -> null
        }

        fun fromConf(conf: Map<String, String>): GpuConfig = GpuConfig(
            enabled = conf[ENABLED_KEY]?.trim() == "1",
            pct = conf[PCT_KEY]?.trim()?.toIntOrNull()?.takeIf { it in PCT_RANGE } ?: DEFAULT_PCT,
        )
    }
}

/** 新版场景实际频率上限：big, mid2, mid, little 的 kHz，最后一列 GPU Hz；0 表示沿用旧配置回退。 */
object SceneCapConfig {
    const val COLUMN_COUNT = 5
    val SCENES = listOf("STATIC", "MEDIA", "MUSIC", "SOCIAL", "READING", "NAV", "CAMERA")
    val CPU_KEYS = listOf("big", "mid2", "mid", "little")
    private val keyPattern = Regex("SCENE_(STATIC|MEDIA|MUSIC|SOCIAL|READING|NAV|CAMERA)_CAP")

    fun isKey(key: String): Boolean = keyPattern.matches(key)

    const val AUTO = "0,0,0,0,0"
    private val decimal = Regex("[0-9]{1,10}")

    // Match the daemon: a partial or malformed row can never supply some columns.
    private fun decode(value: String?, trim: Boolean): List<Long>? {
        val parts = value?.split(',') ?: return null
        if (parts.size != COLUMN_COUNT) return null
        return parts.map { raw ->
            val v = if (trim) raw.trim() else raw
            if (!decimal.matches(v)) return null
            v.toLong()
        }
    }

    fun parse(value: String?): List<Long> = decode(value, false) ?: List(COLUMN_COUNT) { 0L }
    fun normalize(value: String): String? = decode(value, true)?.joinToString(",")

    /** Auto is the previous SoC / user profile, not 100% of hardware. */
    fun automaticPercent(conf: Map<String, String>, scene: String, column: Int): Int {
        require(scene in SCENES && column in 0 until COLUMN_COUNT)
        val row = if (scene == "STATIC") null else decode(conf["APP_CAP_$scene"], false)
            ?.takeIf { values -> values.all { it in 1L..100L } }
        if (column == 4) return row?.get(4)?.toInt() ?: GpuConfig.fromConf(conf).pct
        val global = conf["CPU_PCT_${CPU_KEYS[column].uppercase()}"]?.toIntOrNull()
            ?: listOf(44, 50, 48, 60)[column]
        val base = row?.get(column)?.toInt() ?: global
        val scale = if (row == null && scene != "STATIC" && conf["KTU_SOC_LAYOUT"] == "1") 100
            else conf["SCENE_${scene}_PCT"]?.toIntOrNull()?.coerceIn(1, 100) ?: 100
        return (base.coerceIn(1, 100) * scale / 100).coerceAtLeast(1)
    }
}

data class GpuCluster(
    val supported: Boolean = false,
    val backend: String = "",
    val maxHz: Long = 0L,
    val frequenciesHz: List<Long> = emptyList(),
) {
    /** 仅用于界面估算；没有合适的频点时不把最低频冒充为预期上限。 */
    internal fun previewCapHz(pct: Int): Long? {
        if (!supported || maxHz <= 0L) return null
        val percent = pct.coerceIn(GpuConfig.PCT_RANGE)
        val target = maxHz / 100 * percent + maxHz % 100 * percent / 100
        return frequenciesHz.filter { it <= target }.maxOrNull()
    }
}

data class Clusters(
    val cpu: List<CpuCluster>,
    val gpu: GpuCluster = GpuCluster(),
) {
    companion object {
        fun parse(json: String): Clusters {
            val o = JSONObject(json.trim())
            val arr: JSONArray = o.optJSONArray("cpu") ?: JSONArray()
            val cpus = ArrayList<CpuCluster>(arr.length())
            for (i in 0 until arr.length()) {
                val c = arr.getJSONObject(i)
                val f = c.optJSONArray("freqs") ?: JSONArray()
                val freqs = ArrayList<Long>(f.length())
                for (j in 0 until f.length()) freqs.add(f.optLong(j))
                cpus.add(
                    CpuCluster(
                        pol = c.optString("pol", ""),
                        idx = c.optInt("idx", 0),
                        key = c.optString("key", "mid"),
                        cpus = c.optString("cpus", ""),
                        pct = c.optInt("pct", 0),
                        maxKhz = c.optLong("max", 0),
                        freqs = freqs,
                        hardwareMaxKhz = positiveFrequency(c.opt("hardware_max_khz"))
                            .takeIf { it in 10_000L..10_000_000L } ?: c.optLong("max", 0),
                    )
                )
            }
            val gpu = o.optJSONObject("gpu")?.let { g ->
                val f = g.optJSONArray("frequencies_hz") ?: JSONArray()
                GpuCluster(
                    supported = g.opt("supported") == true,
                    backend = g.optString("backend").takeIf { it == "kgsl" || it == "devfreq" }.orEmpty(),
                    maxHz = positiveFrequency(g.opt("max_hz")),
                    frequenciesHz = (0 until f.length()).map { positiveFrequency(f.opt(it)) }
                        .filter { it > 0L }.distinct().sorted(),
                )
            } ?: GpuCluster()
            return Clusters(cpus, gpu)
        }
    }
}

data class AppEntry(val pkg: String, val label: String)

data class ModuleProp(
    val id: String = "",
    val name: String = "",
    val version: String = "",
    val versionCode: String = "",
    val author: String = "",
    val description: String = "",
) {
    companion object {
        fun parse(text: String): ModuleProp {
            var id = ""
            var name = ""
            var version = ""
            var versionCode = ""
            var author = ""
            var description = ""
            text.lineSequence().forEach { line ->
                val i = line.indexOf('=')
                if (i <= 0) return@forEach
                val k = line.substring(0, i).trim()
                val v = line.substring(i + 1).trim()
                when (k) {
                    "id" -> id = v
                    "name" -> name = v
                    "version" -> version = v
                    "versionCode" -> versionCode = v
                    "author" -> author = v
                    "description" -> description = v
                }
            }
            return ModuleProp(id, name, version, versionCode, author, description)
        }
    }
}

data class AboutInfo(val prop: ModuleProp, val changelog: String) {
    companion object {
        fun parse(raw: String): AboutInfo {
            val marker = "---CHANGELOG---"
            val split = raw.indexOf(marker)
            val propPart = if (split >= 0) raw.substring(0, split) else raw
            val log = if (split >= 0) raw.substring(split + marker.length).trim() else ""
            val prop = ModuleProp.parse(propPart.removePrefix("---PROP---"))
            return AboutInfo(prop, log)
        }
    }
}
