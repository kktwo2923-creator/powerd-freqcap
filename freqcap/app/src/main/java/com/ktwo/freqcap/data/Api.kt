package com.ktwo.freqcap.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.withContext
import org.json.JSONObject

/** 与模块 webroot/api.sh 的子命令一一对应。 */
object Api {

    suspend fun ping(): String = Shell.api("ping")

    suspend fun status(): Status = Status.parse(Shell.api("status"))

    /**
     * 一次 su 调用同时取 status 与 log，减少 root 通道占用。
     * 用随机分隔符切分；任一段以 ERR: 开头则抛异常，调用方应降级为两次单独调用。
     */
    suspend fun statusAndLog(lines: Int): Pair<Status, String> {
        val sep = "@@RQ_SPLIT_${System.nanoTime()}@@"
        val raw = Shell.moduleShell(
            buildString {
                append("sh \"\$MODDIR/webroot/api.sh\" status\n")
                append("echo '").append(sep).append("'\n")
                append("sh \"\$MODDIR/webroot/api.sh\" log ").append(lines)
            }
        )
        val idx = raw.indexOf(sep)
        if (idx < 0) throw Shell.ApiException("状态与日志合并读取失败")
        val statusRaw = raw.substring(0, idx).trim()
        val logRaw = raw.substring(idx + sep.length).trimStart('\n', '\r')
        if (statusRaw.startsWith("ERR:")) {
            throw Shell.ApiException(statusRaw.removePrefix("ERR:").trim())
        }
        if (logRaw.startsWith("ERR:")) {
            throw Shell.ApiException(logRaw.removePrefix("ERR:").trim())
        }
        return Status.parse(statusRaw) to logRaw
    }

    suspend fun log(lines: Int): String = Shell.api("log", lines.toString())

    suspend fun confGet(): Map<String, String> {
        val o = JSONObject(Shell.api("conf_get").trim())
        val map = LinkedHashMap<String, String>()
        val it = o.keys()
        while (it.hasNext()) {
            val k = it.next()
            map[k] = o.optString(k, "")
        }
        return map
    }

    suspend fun confSet(key: String, value: String): String = Shell.api("conf_set", key, value)

    suspend fun confBak(): Boolean = Shell.api("conf_bak").trim() == "yes"

    suspend fun confRestore(): String = Shell.api("conf_restore")

    suspend fun restart(): String = Shell.api("restart")

    // ── 运行引擎（bin = C++ 二进制 / sh = 脚本）──
    suspend fun engineGet(): EngineInfo = EngineInfo.parse(Shell.api("engine_get"))

    /** 切换引擎：后端会停旧起新，耗时约 5~15 秒。 */
    suspend fun engineSet(engine: String): String = Shell.api("engine_set", engine)

    suspend fun clusters(): Clusters = Clusters.parse(Shell.api("clusters"))

    suspend fun governors(): GovList = GovList.parse(Shell.api("governors"))

    suspend fun govTunables(governor: String): GovTunables =
        GovTunables.parse(Shell.api("gov_tunables", governor))

    suspend fun govSet(policy: String, name: String, value: String): String =
        Shell.api("gov_set", policy, name, value)

    /** 深度睡眠状态（开关 + 名单 + 守护状态） */
    suspend fun dsGet(): DsInfo = DsInfo.parse(Shell.api("ds_get"))

    suspend fun dsSet(key: String, value: String): String = Shell.api("ds_set", key, value)

    suspend fun dsAdd(key: String, pkg: String): String = Shell.api("ds_add", key, pkg)

    suspend fun dsDel(key: String, pkg: String): String = Shell.api("ds_del", key, pkg)

    suspend fun fengchiAvailable(): FengchiAvailable =
        FengchiAvailable.parse(Shell.api("fengchi_available"))

    suspend fun fengchiTunables(): FengchiTunables = FengchiTunables.parse(Shell.api("fengchi_tunables"))

    suspend fun fengchiSet(scope: String, policy: String, gov: String, name: String, value: String): String =
        Shell.api("fengchi_set", scope, policy, gov, name, value)

    suspend fun gamesList(): List<String> =
        Shell.api("games_list").lineSequence().map { it.trim() }.filter { it.isNotEmpty() }.toList()

    suspend fun gamesAdd(pkg: String): String = Shell.api("games_add", pkg)

    suspend fun gamesDel(pkg: String): String = Shell.api("games_del", pkg)

    suspend fun appsAll(force: Boolean = false): List<AppEntry> {
        val raw = if (force) Shell.api("apps_all", "force") else Shell.api("apps_all")
        return raw.lineSequence().mapNotNull { line ->
            val l = line.trim()
            if (l.isEmpty()) return@mapNotNull null
            val tab = l.indexOf('\t')
            if (tab < 0) AppEntry(l, l)
            else AppEntry(l.substring(0, tab).trim(), l.substring(tab + 1).trim().ifEmpty { l.substring(0, tab).trim() })
        }.toList()
    }

    suspend fun appIcon(pkg: String): String = Shell.api("app_icon", pkg).trim()

    suspend fun scenePkgsGet(): Map<String, String> {
        val o = JSONObject(Shell.api("scene_pkgs_get").trim())
        val map = LinkedHashMap<String, String>()
        for (k in listOf("media", "music", "social", "reading", "navigation", "camera")) {
            map[k] = o.optString(k, "")
        }
        return map
    }

    suspend fun scenePkgAdd(scene: String, pkg: String): String = Shell.api("scene_pkg_add", scene, pkg)

    suspend fun scenePkgDel(scene: String, pkg: String): String = Shell.api("scene_pkg_del", scene, pkg)

    suspend fun about(): AboutInfo = AboutInfo.parse(Shell.api("about"))

    suspend fun diag(): String = runCatching { Shell.api("diag") }.getOrDefault("")

    /** 配置页一次性并发拉取三份数据，任一失败由调用方决定如何降级。 */
    suspend fun configPage(): Triple<Map<String, String>, Clusters?, FengchiAvailable?> = coroutineScope {
        val conf = async(Dispatchers.IO) { confGet() }
        val clusters = async(Dispatchers.IO) { runCatching { clusters() }.getOrNull() }
        val feng = async(Dispatchers.IO) { runCatching { fengchiAvailable() }.getOrNull() }
        Triple(conf.await(), clusters.await(), feng.await())
    }

    suspend fun loadAll(force: Boolean = false): Pair<List<String>, List<AppEntry>> = coroutineScope {
        val games = async(Dispatchers.IO) { gamesList() }
        val apps = async(Dispatchers.IO) { appsAll(force) }
        games.await() to apps.await()
    }

    suspend fun sceneAndApps(scene: String): Pair<Map<String, String>, List<AppEntry>> = coroutineScope {
        val sc = async(Dispatchers.IO) { scenePkgsGet() }
        val apps = async(Dispatchers.IO) { appsAll() }
        sc.await() to apps.await()
    }

    suspend fun iconsFor(pkgs: List<String>): Map<String, String> = coroutineScope {
        pkgs.map { pkg -> async(Dispatchers.IO) { pkg to runCatching { appIcon(pkg) }.getOrDefault("") } }
            .awaitAll()
            .toMap()
    }

    suspend fun probeIcons(pkgs: List<String>): Map<String, String> = withContext(Dispatchers.IO) {
        iconsFor(pkgs)
    }
}
