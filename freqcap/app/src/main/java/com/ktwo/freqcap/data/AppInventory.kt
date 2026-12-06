package com.ktwo.freqcap.data

private val PackageName = Regex("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)*")

internal fun String.isInventoryPackage() = length <= 255 && PackageName.matches(this)

/** Inventory comes from the root module, not from an accessibility service. */
internal fun inventoryReadHint(rootUnavailable: Boolean, detail: String?): String =
    if (rootUnavailable) "Root 未授权：请在 Root 管理器授予 FreqCap 权限后点击重试"
    else "${detail?.takeIf { it.isNotBlank() } ?: "未知错误"}；请确认模块已更新、Root 已授权，然后点击重试（无需开启无障碍）"

/** A successful Android inventory is non-empty; never treat missing/malformed stdout as a refresh. */
internal fun parseAppInventory(raw: String): List<AppEntry> {
    val byPackage = LinkedHashMap<String, AppEntry>()
    for (line in raw.lineSequence().filterNot { it.isBlank() }) {
        val pkg = line.substringBefore('\t').trim()
        require(pkg.isInventoryPackage()) { "应用列表返回了无效数据" }
        val label = line.substringAfter('\t', "").trim().ifEmpty { pkg }
        val previous = byPackage[pkg]
        if (previous == null || previous.label == pkg) byPackage[pkg] = AppEntry(pkg, label)
    }
    require(byPackage.isNotEmpty()) { "未读取到应用列表" }
    return byPackage.values.toList()
}

/** No truncation: only the viewport decides how many results to compose. */
internal fun searchAppInventory(
    apps: List<AppEntry>,
    query: String,
    exclude: Set<String> = emptySet(),
): List<AppEntry> {
    val term = query.trim()
    val pool = if (exclude.isEmpty()) apps else apps.filterNot { it.pkg in exclude }
    if (term.isEmpty()) return pool
    val (exact, partial) = pool.filter {
        it.pkg.contains(term, ignoreCase = true) || it.label.contains(term, ignoreCase = true)
    }.partition { it.pkg.equals(term, ignoreCase = true) }
    return exact + partial
}

/** Policy keys may outlive an uninstall; only the inventory can supply display rows. */
internal fun installedAppsWithPolicies(apps: List<AppEntry>, applied: Set<String>): List<AppEntry> =
    apps.filter { it.pkg in applied }
