package com.ktwo.freqcap.data

import org.json.JSONArray
import org.json.JSONObject

/** The wire value advanced means fixed ceilings. Only smart runs EM. */
enum class EnergyMode(val wire: String, val label: String) {
    Off("off", "关闭"), Observe("observe", "仅观察"), Apply("apply", "应用"),
    Compat("compat", "兼容应用"), Auto("auto", "观察后自动应用");

    fun supportedBy(code: Int) = when (this) {
        Auto -> code >= 1415
        Compat -> code >= 1414
        else -> code >= 1412
    }

    companion object {
        fun parse(raw: Any?): EnergyMode? = entries.find { it.wire == raw }
    }
}

internal const val EM_KEY = "SMART_EM"
internal const val PASSIVE_KEY = "SMART_PASSIVE"

internal data class EnergyOptions(val version: Int, val mode: EnergyMode?, val passive: Boolean?) {
    val supported: Boolean get() = version >= 1412 && mode != null

    companion object {
        fun read(code: Int?, conf: Map<String, String>): EnergyOptions {
            val version = code ?: 0
            val mode = EnergyMode.parse(conf[EM_KEY])?.takeIf { it.supportedBy(version) }
            val passive = if (version >= 1413 && mode != null) when (conf[PASSIVE_KEY]) {
                "1" -> true
                "0" -> false
                else -> null
            } else null
            return EnergyOptions(version, mode, passive)
        }
    }
}

private val policyId = Regex("policy(?:[0-9]|[12][0-9]|3[01])")
private val columns = listOf("khz", "capacity", "model_uw", "cost", "inefficient")
private val tiers = listOf("eco", "balanced", "performance", "fast")
private fun integer(raw: Any?, range: LongRange): Long? = when (raw) {
    is Int -> raw.toLong()
    is Long -> raw
    else -> null
}?.takeIf { it in range }
private fun JSONObject.number(key: String, range: IntRange): Int? =
    integer(opt(key), range.first.toLong()..range.last.toLong())?.toInt()
private fun JSONArray.value(i: Int, range: LongRange) = requireNotNull(integer(opt(i), range))

internal enum class EnergySource(val label: String) {
    Kernel("原生容量 · 微瓦表"), Scaled("推导容量 · 微瓦表"), Legacy("推导容量 · 毫瓦表")
}

internal data class EnergyPoint(val khz: Long, val capacity: Long, val uw: Long, val cost: Long, val skipped: Boolean)
internal data class EnergyCluster(
    val policy: String, val source: EnergySource? = null, val problem: String? = null,
    val points: List<EnergyPoint> = emptyList(), val references: List<Long> = emptyList(),
    val emMaxKhz: Long? = null, val malformed: Boolean = false,
) {
    val eligible = points.filterNot { it.skipped }
    val ready get() = source != null && problem == null && eligible.size >= 4 && references.size == 4
}

internal data class EnergyPlan(
    val configured: EnergyMode,
    val policies: List<EnergyCluster>,
    val compatKhz: Map<String, List<Long>> = emptyMap(),
) {
    val ready = policies.count { it.ready }
    fun compatCount(topology: Clusters?): Int = topology?.cpu?.count { c ->
        val table = compatKhz[c.pol]
        table != null && table == c.freqs.sorted() && table.last() == c.maxKhz &&
            table.zipWithNext().any { (lo, hi) -> hi - lo <= hi / 10 }
    } ?: 0

    fun canObservePower(topology: Clusters?): Boolean = topology != null && matches(topology) &&
        ready < policies.size && topology.cpu.all { c ->
            val f = c.freqs.sorted()
            f.size in 2..64 && f.all { it in 10_000L..10_000_000L } &&
                f.zipWithNext().all { (a, b) -> a < b } && f.last() == c.maxKhz
        }

    fun matches(topology: Clusters?): Boolean {
        val cpus = topology?.cpu ?: return false
        if (cpus.isEmpty() || cpus.map { it.pol }.toSet().size != cpus.size) return false
        if (policies.map { it.policy }.toSet() != cpus.map { it.pol }.toSet()) return false
        return policies.filter { it.ready }.all { domain ->
            val cpu = cpus.first { it.pol == domain.policy }
            domain.points.map { it.khz } == cpu.freqs.sorted() && domain.points.last().khz == cpu.maxKhz
        }
    }

    companion object {
        fun parse(text: String, version: Int): EnergyPlan {
            require(version >= 1412 && text.length in 2..131072)
            val j = JSONObject(text)
            require(j.number("schema", 1..1) == 1 && j.opt("source") == "kernel_em")
            require(j.opt("measured") == false && j.opt("writes") == false)
            val keys = j.getJSONArray("columns")
            require(keys.length() == columns.size && columns.indices.all { keys.opt(it) == columns[it] })
            val items = j.getJSONArray("cpu")
            require(items.length() in 0..8)
            val names = mutableSetOf<String>()
            var advertised = 0
            val rows = List(items.length()) { i ->
                val raw = items.getJSONObject(i)
                val pol = raw.getString("pol")
                require(policyId.matches(pol) && names.add(pol))
                val reason = when (raw.opt("status")) {
                    "missing" -> "未读到这簇的能量表，可能与内核或权限有关。"
                    "frequency_table" -> "常规频率表缺失或不一致。"
                    "domain" -> "CPU 拓扑或功率单位不匹配。"
                    "curve" -> "曲线数据不完整，或未通过成本校验。"
                    "ready" -> null
                    else -> "未知的能量表状态。"
                }
                if (reason != null) EnergyCluster(pol, problem = reason) else {
                    advertised++
                    try { domain(raw, pol, version) }
                    catch (_: Exception) { EnergyCluster(pol, problem = "频点校验失败，已隐藏此簇数据。", malformed = true) }
                }
            }
            require(j.number("ready", 0..items.length()) == advertised)
            val configured = requireNotNull(EnergyMode.parse(j.opt("configured")))
            require(configured.supportedBy(version))
            val compat = mutableMapOf<String, List<Long>>()
            if (version >= 1414 && j.has("compat_khz")) {
                val tables = j.getJSONObject("compat_khz")
                val it = tables.keys()
                while (it.hasNext()) {
                    val name = it.next()
                    require(rows.any { r -> r.policy == name && !r.ready && !r.malformed })
                    val raw = tables.getJSONArray(name)
                    require(raw.length() in 2..64)
                    val list = List(raw.length()) { i -> raw.value(i, 10_000L..10_000_000L) }
                    require(list.zipWithNext().all { (a, b) -> a < b })
                    compat[name] = list
                }
            }
            return EnergyPlan(configured, rows, compat)
        }

        private fun domain(j: JSONObject, pol: String, version: Int): EnergyCluster {
            val source = when (j.opt("abi")) {
                "capacity_uw" -> EnergySource.Kernel
                "freq_uw" -> EnergySource.Scaled
                "freq_mw" -> EnergySource.Legacy
                null -> { require(version == 1412); EnergySource.Kernel }
                else -> error("unknown ABI")
            }
            val modern = source == EnergySource.Kernel
            if (version == 1412) require(modern)
            val maximum = if (!j.has("abi")) null else {
                require(j.opt("capacity_source") == if (modern) "kernel" else "cpu_capacity_scaled")
                require(j.opt("inefficient_source") == if (source == EnergySource.Legacy) "computed" else "kernel")
                require(j.opt("cost_basis") == if (modern) "10uw_per_capacity" else "power_times_fmax_over_frequency")
                requireNotNull(integer(j.opt("em_max_khz"), 10_000L..10_000_000L))
            }
            val raw = j.getJSONArray("points")
            require(raw.length() in 4..64 && j.number("regular", 4..64) == raw.length())
            val points = List(raw.length()) { i ->
                val a = raw.getJSONArray(i)
                require(a.length() == 5)
                val khz = a.value(0, 10_000L..10_000_000L)
                val cap = a.value(1, 1L..1024L)
                val uw = a.value(2, 1L..65_535_000L)
                if (source == EnergySource.Legacy) require(uw % 1000L == 0L) else require(uw <= 64_000_000)
                val cost = a.value(3, 1L..65_535_000_000L)
                require(cost == if (modern) 10L * uw / cap else requireNotNull(maximum) * uw / khz)
                EnergyPoint(khz, cap, uw, cost, a.value(4, 0L..1L) == 1L)
            }
            require(points.zipWithNext().all { (a, b) ->
                a.khz < b.khz && a.capacity < b.capacity && (a.uw < b.uw ||
                    (source == EnergySource.Legacy && a.uw == b.uw && a.skipped && b.cost < a.cost))
            })
            require(!points.last().skipped && (maximum == null || maximum >= points.last().khz))
            val usable = points.filterNot { it.skipped }
            require(usable.size >= 4 && j.number("usable", 4..64) == usable.size)
            val ref = j.getJSONObject("reference_khz")
            val refs = tiers.map { tier ->
                requireNotNull(integer(ref.opt(tier), 10_000L..10_000_000L)).also { f -> require(usable.any { it.khz == f }) }
            }
            require(refs.zipWithNext().all { (a,b) -> a <= b }) // ties are valid
            return EnergyCluster(pol,source,points = points,references = refs,emMaxKhz = maximum)
        }
    }
}

data class BatteryPair(val policy: Int, val lowKhz: Int, val highKhz: Int, val lowUw: Int, val highUw: Int)
data class PassiveSample(val state: String, val windows: Int, val systemUw: Int?, val pair: BatteryPair?)

data class EnergyTelemetry(
    val mode: EnergyMode, val ready: Int, val candidates: Int, val selected: Int,
    val passive: PassiveSample?,
    val reason: String? = null, val streak: Int? = null,
    val compatReady: Int = 0, val compatCandidates: Int = 0, val compatSelected: Int = 0,
    val elapsedSec: Int? = null, val sampleCount: Int? = null,
    val recentUw: Int? = null, val recentAgeSec: Int? = null,
    val autoStreak: Int? = null, val autoApplied: Int? = null,
) {
    companion object {
        fun read(o: JSONObject, mode: LimitMode?): EnergyTelemetry? {
            if (mode != LimitMode.Advanced || o.number("status_schema",2..2) != 2 ||
                o.opt("runtime_sample") != "current" || o.number("alive",1..1) != 1 ||
                o.number("paused",0..0) != 0 || o.opt("state") !in setOf("running", "game")) return null
            val code = o.number("module_version_code",1412..Int.MAX_VALUE) ?: return null
            val em = EnergyMode.parse(o.opt("em_mode"))?.takeIf { it.supportedBy(code) } ?: return null
            val ready = o.number("em_ready",0..8) ?: return null
            val candidates = o.number("em_candidates",0..ready) ?: return null
            val selected = o.number("em_selected",0..candidates) ?: return null
            val auto = em == EnergyMode.Auto
            if ((!auto && em != EnergyMode.Apply && selected > 0) || (em == EnergyMode.Off && ready != 0)) return null
            val passive = if (code >= 1413 && em != EnergyMode.Off && o.opt("state") == "running" &&
                o.opt("scene") !in setOf("game", "blacklist", "static", "unknown")) readPassive(o) else null
            if (code < 1414) return if (em == EnergyMode.Compat) null else EnergyTelemetry(em, ready, candidates, selected, passive)
            val cr = o.number("compat_ready", 0..(8 - ready)) ?: return null
            val cc = o.number("compat_candidates", 0..cr) ?: return null
            val cs = o.number("compat_selected", 0..cc) ?: return null
            if ((!auto && em != EnergyMode.Compat && cs != 0) ||
                (!auto && em != EnergyMode.Compat && em != EnergyMode.Observe && cr != 0) ||
                (em == EnergyMode.Compat && candidates != 0)) return null
            val live = em != EnergyMode.Off && o.opt("state") == "running" && o.opt("screen") == "on" &&
                o.opt("scene") !in setOf("game", "blacklist", "static", "unknown")
            val stable = if (auto) o.number("em_auto_streak", 0..3) ?: return null else null
            val applied = if (auto) o.number("em_auto_applied", 0..(selected + cs)) ?: return null else null
            if (auto) {
                val count = candidates + cc
                if (selected + cs > 0 && stable != 3) return null
                if (stable != 0 && (count == 0 || o.number("em_streak",3..3) == null)) return null
                if (count > 0 && (!live || (o.opt("fg") as? String).isNullOrBlank())) return null
                if (o.opt("em_reason") == "verified" && applied == 0) return null
            }
            val age = o.number("passive_age_sec", 0..300)
            val recent = o.number("passive_recent_uw", 100_000..20_000_000)?.takeIf {
                live && age != null && passive != null && passive.state !in setOf("off", "model")
            }
            val sampling = live && passive?.state in setOf("warming", "collecting")
            return EnergyTelemetry(em, ready, candidates, selected, passive,
                (o.opt("em_reason") as? String)?.takeIf { it.length in 1..16 }, o.number("em_streak", 0..3),
                cr, cc, cs, o.number("passive_elapsed_sec", 0..71).takeIf { sampling },
                o.number("passive_samples", 0..142).takeIf { sampling }, recent, age.takeIf { recent != null },
                stable, applied)
        }

        private fun readPassive(o: JSONObject): PassiveSample? {
            val state = o.opt("passive_state") as? String ?: return null
            val windows = o.number("passive_windows", 0..4) ?: return null
            val uw = o.number("passive_system_uw",100_000..20_000_000)
            when (state) {
                "collecting" -> if (windows !in 1..3 || uw == null) return null
                "paired", "unmatched" -> if (windows != 4 || uw == null) return null
                "off", "guard", "model", "panel", "meter", "residency", "table", "boundary", "drift", "expired", "warming" ->
                    return if (windows == 0) PassiveSample(state,0,null,null) else null
                else -> return null
            }
            if (o.opt("screen") != "on" || (o.opt("fg") as? String).isNullOrBlank()) return null
            if (state != "paired") return PassiveSample(state,windows,uw,null)
            val p = o.optJSONObject("passive_pair") ?: return null
            val id = p.number("policy",0..31) ?: return null
            val lo = p.number("low_khz",10_000..9_999_999) ?: return null
            val hi = p.number("high_khz",lo+1..10_000_000) ?: return null
            val low = p.number("low_system_uw",100_000..20_000_000) ?: return null
            val high = p.number("high_system_uw",100_000..20_000_000) ?: return null
            return PassiveSample(state,windows,uw,BatteryPair(id,lo,hi,low,high))
        }
    }
}

/** The UI and the last read immediately before a write share this gate. */
internal fun energyWritePermitted(
    code: Int, saved: Map<String, String>, key: String, value: String,
    plan: EnergyPlan?, topology: Clusters?,
): Boolean {
    val opt = EnergyOptions.read(code, saved)
    if (!opt.supported || saved[key] == value) return false
    if (key == EM_KEY && value == EnergyMode.Off.wire) return true
    if (key == PASSIVE_KEY && value == "0") return opt.passive == true
    if (LimitMode.fromWire(saved["LIMIT_MODE"]) != LimitMode.Advanced ||
        (saved["INTERVAL"]?.trim()?.toIntOrNull() ?: 0) !in 1..5) return false
    if (key == EM_KEY && value == EnergyMode.Observe.wire) return true
    if (plan == null || !plan.matches(topology) || plan.policies.any { it.malformed }) return false
    val compatMatches = plan.compatKhz.all { (name, f) ->
        val c = topology?.cpu?.singleOrNull { it.pol == name }
        c != null && f == c.freqs.sorted() && f.last() == c.maxKhz
    }
    return when (key) {
        EM_KEY -> when (value) {
            EnergyMode.Apply.wire -> plan.ready > 0
            EnergyMode.Compat.wire -> code >= 1414 && compatMatches && plan.compatCount(topology) > 0
            EnergyMode.Auto.wire -> code >= 1415 && compatMatches &&
                (plan.ready > 0 || plan.compatCount(topology) > 0)
            else -> false
        }
        PASSIVE_KEY -> value == "1" && opt.passive == false && opt.mode != EnergyMode.Off &&
            plan.canObservePower(topology) && (code < 1414 || plan.policies.all { d ->
                d.ready || topology?.cpu?.singleOrNull { it.pol == d.policy }?.freqs?.sorted() == plan.compatKhz[d.policy]
            })
        else -> false
    }
}
