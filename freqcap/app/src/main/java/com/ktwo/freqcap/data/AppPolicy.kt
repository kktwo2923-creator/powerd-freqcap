package com.ktwo.freqcap.data

import org.json.JSONObject
import org.json.JSONTokener

/** 与 app_policy_set 的 key 一一对应。默认分类在有效策略快照中省略。 */
internal enum class AppPolicy(val key: String, val label: String) {
    Default("default", "普通应用"),
    Blacklist("blacklist", "黑名单 · 系统接管"),
    Game("game", "游戏"),
    Media("media", "视频"),
    Music("music", "音乐"),
    Social("social", "社交"),
    Reading("reading", "阅读"),
    Navigation("navigation", "导航"),
    Camera("camera", "相机");

    companion object {
        private val byKey = entries.associateBy { it.key }
        fun fromKey(key: String): AppPolicy? = byKey[key]
    }
}

/** An invalid response must not replace the previous snapshot or confirm a reset to default. */
internal data class AppPolicySnapshot(val policies: Map<String, AppPolicy>, val supportsBlacklist: Boolean)

internal fun parseAppPolicies(raw: String): Map<String, AppPolicy> = parseAppPolicySnapshot(raw).policies

internal fun parseAppPolicySnapshot(raw: String): AppPolicySnapshot {
    val json = JSONTokener(raw)
    val root = json.nextValue() as? JSONObject
    require(root != null && json.nextClean() == '\u0000') { "策略响应不是有效的 JSON 对象" }
    val policies = requireNotNull(root.optJSONObject("policies")) { "策略响应缺少 policies 对象" }
    val choices = buildMap {
        val packages = policies.keys()
        while (packages.hasNext()) {
            val pkg = packages.next()
            require(pkg.isInventoryPackage()) { "策略响应含无效包名" }
            val key = policies.opt(pkg) as? String
            val policy = requireNotNull(key?.let(AppPolicy::fromKey)) { "策略响应含未知策略" }
            if (policy != AppPolicy.Default) put(pkg, policy)
        }
    }
    return AppPolicySnapshot(choices, root.opt("supports_blacklist") == true)
}

internal fun Map<String, AppPolicy>.policyFor(pkg: String): AppPolicy = get(pkg) ?: AppPolicy.Default
