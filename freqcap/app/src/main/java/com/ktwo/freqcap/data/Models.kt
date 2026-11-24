package com.ktwo.freqcap.data

import org.json.JSONArray
import org.json.JSONObject

/** 状态数据的新鲜度：Unknown = 从未读成功，Fresh = 12 秒内成功过，Stale = 超过 12 秒未成功。 */
enum class Freshness { Unknown, Fresh, Stale }

/** 纯函数，便于 JVM 单测；窗口集中在这里，后续可调。 */
object StatusFreshness {
    const val MAX_AGE_MS = 12_000L

    fun of(nowMs: Long, fetchedAtMs: Long, maxAgeMs: Long = MAX_AGE_MS): Freshness = when {
        fetchedAtMs <= 0L -> Freshness.Unknown
        nowMs - fetchedAtMs <= maxAgeMs -> Freshness.Fresh
        else -> Freshness.Stale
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
    /** 当前引擎：bin = C++ 二进制（默认）/ sh = 脚本 */
    val engine: String = "bin",
    /** 后端状态序号（若提供 seq/stseq）；仅用于诊断，新鲜度仍以 App 侧成功时间为准。 */
    val seq: Long = 0L,
    /** 后端时间戳（若提供 ts/updated_at），单位秒。 */
    val ts: Long = 0L,
) {
    companion object {
        fun parse(json: String): Status {
            val o = JSONObject(json.trim())
            return Status(
                state = o.optString("state", "unknown"),
                alive = o.optInt("alive", 0) == 1,
                paused = o.optInt("paused", 0) == 1,
                pid = o.optString("pid", ""),
                gamePkg = o.optString("game_pkg", ""),
                gpuResult = o.optString("gpu_result", ""),
                lastSeen = o.optString("last_seen", ""),
                screen = o.optString("screen", ""),
                scene = o.optString("scene", ""),
                soc = o.optString("soc", ""),
                engine = o.optString("engine", "bin").ifEmpty { "bin" },
                seq = firstPositive(o, "seq", "stseq"),
                ts = firstPositive(o, "ts", "updated_at", "updatedAt"),
            )
        }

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

/**
 * 运行引擎：engine = 配置值（下次启动用哪个），running = 当前实际在跑的，
 * available = 可切的（缺可执行文件的不在其中）。
 */
data class EngineInfo(
    val engine: String = "bin",
    val running: String = "",
    val available: List<String> = listOf("bin"),
    val alive: Boolean = false,
) {
    fun has(e: String): Boolean = available.any { it == e }
    companion object {
        fun parse(raw: String): EngineInfo {
            val o = JSONObject(raw.trim())
            val avail = ArrayList<String>()
            val s = o.optString("available", "bin")
            for (p in s.split(' ')) if (p.isNotBlank()) avail.add(p.trim())
            return EngineInfo(
                engine = o.optString("engine", "bin").ifEmpty { "bin" },
                running = o.optString("running", ""),
                available = avail.ifEmpty { arrayListOf("bin") },
                alive = o.optInt("alive", 0) == 1,
            )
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
)

data class GpuInfo(
    val maxHz: Long,
    val freqsHz: List<Long>,
    val maxSrc: String,
)

data class Clusters(
    val cpu: List<CpuCluster>,
    val gpu: GpuInfo?,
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
                    )
                )
            }
            val g = o.optJSONObject("gpu")
            val gpu = if (g == null || g == JSONObject.NULL) null else {
                val f = g.optJSONArray("freqs_hz") ?: JSONArray()
                val freqs = ArrayList<Long>(f.length())
                for (j in 0 until f.length()) freqs.add(f.optLong(j))
                GpuInfo(
                    maxHz = g.optLong("max_hz", 0),
                    freqsHz = freqs,
                    maxSrc = g.optString("max_src", "hw"),
                )
            }
            return Clusters(cpus, gpu)
        }
    }
}

data class GovList(
    val policies: List<String>,
    val governors: List<String>,
    val current: String,
) {
    companion object {
        fun parse(json: String): GovList {
            val o = JSONObject(json.trim())
            fun strList(key: String): List<String> {
                val a = o.optJSONArray(key) ?: return emptyList()
                val out = ArrayList<String>(a.length())
                for (i in 0 until a.length()) out.add(a.optString(i))
                return out
            }
            return GovList(strList("policies"), strList("governors"), o.optString("current", ""))
        }
    }
}

data class GovParam(
    val name: String,
    val path: String,
    val value: String,
    val label: String,
    val min: Long,
    val max: Long,
    val step: Long,
    val unit: String,
    val kind: String,
    val desc: String,
)

data class GovGroup(
    val policy: String,
    val cpus: String,
    val dir: String,
    val params: List<GovParam>,
)

data class GovTunables(
    val present: Boolean,
    val groups: List<GovGroup>,
) {
    companion object {
        fun parse(json: String): GovTunables {
            val o = JSONObject(json.trim())
            val present = o.optBoolean("present", false)
            val arr = o.optJSONArray("groups") ?: JSONArray()
            val groups = ArrayList<GovGroup>(arr.length())
            for (i in 0 until arr.length()) {
                val g = arr.getJSONObject(i)
                val pa = g.optJSONArray("params") ?: JSONArray()
                val params = ArrayList<GovParam>(pa.length())
                for (j in 0 until pa.length()) {
                    val p = pa.getJSONObject(j)
                    params.add(
                        GovParam(
                            name = p.optString("name", ""),
                            path = p.optString("path", ""),
                            value = p.optString("value", ""),
                            label = p.optString("label", ""),
                            min = p.optLong("min", 0),
                            max = p.optLong("max", 100),
                            step = p.optLong("step", 1).coerceAtLeast(1),
                            unit = p.optString("unit", "-"),
                            kind = p.optString("kind", "int"),
                            desc = p.optString("desc", ""),
                        )
                    )
                }
                groups.add(GovGroup(g.optString("policy", ""), g.optString("cpus", ""), g.optString("dir", ""), params))
            }
            return GovTunables(present, groups)
        }
    }
}

data class FengchiParam(
    val id: String,
    val name: String,
    val scope: String,
    val policy: String,
    val gov: String,
    val label: String,
    val value: String,
    val type: String,
    val desc: String,
)

data class FengchiGroup(
    val id: String,
    val label: String,
    val scope: String,
    val policy: String,
    val gov: String,
    val pending: Boolean,
    val params: List<FengchiParam>,
)

data class FengchiTunables(val groups: List<FengchiGroup>) {
    companion object {
        fun parse(json: String): FengchiTunables {
            val o = JSONObject(json.trim())
            val arr = o.optJSONArray("groups") ?: JSONArray()
            val groups = ArrayList<FengchiGroup>(arr.length())
            for (i in 0 until arr.length()) {
                val g = arr.getJSONObject(i)
                val pa = g.optJSONArray("params") ?: JSONArray()
                val params = ArrayList<FengchiParam>(pa.length())
                for (j in 0 until pa.length()) {
                    val p = pa.getJSONObject(j)
                    params.add(
                        FengchiParam(
                            id = p.optString("id", ""),
                            name = p.optString("name", ""),
                            scope = p.optString("scope", ""),
                            policy = p.optString("policy", ""),
                            gov = p.optString("gov", ""),
                            label = p.optString("label", p.optString("name", "")),
                            value = p.optString("value", ""),
                            type = p.optString("type", "text"),
                            desc = p.optString("desc", ""),
                        )
                    )
                }
                groups.add(
                    FengchiGroup(
                        id = g.optString("id", ""),
                        label = g.optString("label", ""),
                        scope = g.optString("scope", ""),
                        policy = g.optString("policy", ""),
                        gov = g.optString("gov", ""),
                        pending = (g.optInt("pending", 0) == 1) || g.optString("pending", "0") == "1",
                        params = params,
                    )
                )
            }
            return FengchiTunables(groups)
        }
    }
}

data class FengchiAvailable(val available: Boolean, val governors: String) {
    companion object {
        fun parse(json: String): FengchiAvailable {
            val o = JSONObject(json.trim())
            val a = o.opt("available")
            val avail = when (a) {
                is Boolean -> a
                is Number -> a.toInt() == 1
                is String -> a == "1"
                else -> false
            }
            return FengchiAvailable(avail, o.optString("governors", ""))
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


/** 深度睡眠名单条目 */
data class DsEntry(val pkg: String, val label: String)

/** 深度睡眠（Doze 收口）状态 */
data class DsInfo(
    val enable: Boolean,
    val push: List<DsEntry>,
    val white: List<DsEntry>,
    val state: String,
) {
    companion object {
        fun parse(json: String): DsInfo {
            val o = JSONObject(json.trim())
            fun arr(key: String): List<DsEntry> {
                val a = o.optJSONArray(key) ?: return emptyList()
                return (0 until a.length()).mapNotNull { i ->
                    val e = a.optJSONObject(i) ?: return@mapNotNull null
                    val pkg = e.optString("pkg", "")
                    if (pkg.isEmpty()) null else DsEntry(pkg, e.optString("label", pkg))
                }
            }
            return DsInfo(
                enable = o.optString("enable") == "1",
                push = arr("push"),
                white = arr("white"),
                state = o.optString("state", "off"),
            )
        }
    }
}