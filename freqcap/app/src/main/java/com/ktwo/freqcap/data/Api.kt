package com.ktwo.freqcap.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.withContext
import org.json.JSONObject

/** App 与模块原生命令接口；页面不直接读取 sysfs。 */
object Api {

    suspend fun status(): Status {
        val endpoint = Shell.moduleEndpoint()
        val state = Status.parse(Shell.api("status", timeoutMs = 5_000))
        return if (endpoint.isLegacy) state.copy(
            moduleVersionCode = endpoint.versionCode.takeIf { it > 0 },
        ) else state
    }

    internal suspend fun saverStatus(): SaverStatus {
        if (Shell.moduleEndpoint().isLegacy) throw Shell.ApiException("未知命令")
        return parseSaverStatus(Shell.api("saver", "status", timeoutMs = 6_000))
    }

    internal suspend fun setSaver(setting: SaverSetting, on: Boolean) {
        if (Shell.moduleEndpoint().isLegacy) throw Shell.ApiException("未知命令")
        checkSaverReply(Shell.api("saver", *setting.args(on).toTypedArray()), setting, on)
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

    suspend fun restart(): String = Shell.api("restart", timeoutMs = 30_000)

    suspend fun modeSet(mode: LimitMode): String = Shell.api("mode_set", mode.wireValue, timeoutMs = 30_000)

    suspend fun clusters(): Clusters = Clusters.parse(Shell.api("clusters"))

    internal suspend fun energyPlan(code: Int): EnergyPlan = withContext(Dispatchers.IO) {
        val endpoint = Shell.moduleEndpoint()
        check(!endpoint.isLegacy && code >= 1412 && endpoint.versionCode == code)
        EnergyPlan.parse(Shell.api("energy_plan", timeoutMs = 10_000), code)
    }

    internal suspend fun setEnergy(code: Int, key: String, value: String) {
        val endpoint = Shell.moduleEndpoint()
        check(!endpoint.isLegacy && endpoint.versionCode == code)
        require(when (key) {
            EM_KEY -> EnergyMode.parse(value)?.supportedBy(code) == true
            PASSIVE_KEY -> code >= 1413 && value in setOf("0", "1")
            else -> false
        })
        check(confSet(key, value).trim() == "OK")
    }

    internal suspend fun appPoliciesGet(): AppPolicySnapshot =
        parseAppPolicySnapshot(Shell.api("app_policies_get"))

    internal suspend fun appPolicySet(pkg: String, policy: AppPolicy) {
        require(pkg.isInventoryPackage()) { "包名无效" }
        if (Shell.api("app_policy_set", pkg, policy.key).trim() != "OK") {
            throw Shell.ApiException("模块未确认写入")
        }
    }

    suspend fun appsAll(force: Boolean = false): List<AppEntry> {
        val raw = if (force) Shell.api("apps_all", "force", timeoutMs = 25_000)
        else Shell.api("apps_all", timeoutMs = 25_000)
        return parseAppInventory(raw)
    }

    suspend fun appIcon(pkg: String): String = Shell.api("app_icon", pkg).trim()

    suspend fun about(): AboutInfo = AboutInfo.parse(Shell.api("about"))

    suspend fun diag(): String = runCatching { Shell.api("diag") }.getOrDefault("")

    suspend fun configPage(): Pair<Map<String, String>, Clusters?> = coroutineScope {
        val conf = async(Dispatchers.IO) { confGet() }
        val clusters = async(Dispatchers.IO) { runCatching { clusters() }.getOrNull() }
        conf.await() to clusters.await()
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
