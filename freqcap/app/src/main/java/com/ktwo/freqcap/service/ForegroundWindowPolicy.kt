package com.ktwo.freqcap.service

internal data class ForegroundWindowEvent(val windowId: Int, val packageName: String)

internal data class ForegroundWindow(
    val id: Int,
    val packageName: String?,
    val focused: Boolean,
    val area: Long,
    val isApplication: Boolean = true,
    val active: Boolean = false,
)

// Keep Kin's non-app exclusions here; launchers and other scene/ignore rules belong to the daemon.
private val ignoredPackages = setOf(
    "com.android.systemui", "com.oplus.systemui", "com.coloros.systemui",
    "android", "com.android.intentresolver",
)
private val packagePattern = Regex("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+")

internal fun isForegroundPackage(packageName: String, imePackages: Set<String>): Boolean =
    packageName.length <= 255 && packageName !in ignoredPackages && packageName !in imePackages &&
        packagePattern.matches(packageName)

internal fun selectForegroundPackage(
    event: ForegroundWindowEvent?,
    windows: List<ForegroundWindow>,
    imePackages: Set<String>,
    focusedOnly: Boolean,
    maxRootReads: Int = Int.MAX_VALUE,
    readActiveRoot: (() -> Pair<Int, String>?)? = null,
    readPackage: (ForegroundWindow) -> String? = { it.packageName },
): String? {
    var remaining = maxRootReads.coerceAtLeast(0)
    fun activePackage(expected: ForegroundWindow?, matchingEvent: String? = null): String? {
        if (readActiveRoot == null || remaining <= 0) return matchingEvent
        remaining--
        val (id, pkg) = readActiveRoot() ?: return matchingEvent
        if (id < 0 || (expected != null && id != expected.id)) return null
        // Never convert a known IME, system or overlay window into an application.
        if (windows.isNotEmpty() && windows.none { it.id == id && it.isApplication }) return null
        return pkg.takeIf { isForegroundPackage(it, imePackages) }
    }
    // Some ROMs return an empty list even while the active root is usable.
    // A window-state event alone must not turn into a persistent private hint.
    if (windows.isEmpty()) return activePackage(null)
    var eventWindow: ForegroundWindow? = null
    var eventWindowPackage: String? = null
    // A fresh window-state event can lead a valid snapshot. An empty or failed
    // snapshot, however, is not evidence that a particular window is in front.
    if (event != null && isForegroundPackage(event.packageName, imePackages)) {
        val window = windows.firstOrNull { it.id == event.windowId }
        if (window == null && windows.any { it.isApplication }) return event.packageName
        if (window?.isApplication == true && remaining > 0) {
            remaining--
            eventWindow = window
            eventWindowPackage = readPackage(window)
            if (eventWindowPackage == event.packageName) return event.packageName
        }
    }

    // Rank cheap window metadata first; only resolve roots until a candidate wins.
    // Input focus (not accessibility focus) beats area, including in split screen.
    val candidates = windows.asSequence()
        .filter { it.isApplication && (it.focused || it.active || (!focusedOnly && it.area > 0)) }
        .sortedWith(compareByDescending<ForegroundWindow> { it.focused }
            .thenByDescending { it.active }.thenByDescending { it.area })
    for (window in candidates) {
        val pkg = if (window === eventWindow) eventWindowPackage else {
            if (remaining == 0) break
            remaining--
            readPackage(window)
        }
        if (pkg != null && isForegroundPackage(pkg, imePackages)) return pkg
        if (pkg == null && (window.focused || window.active)) {
            // Do not substitute the largest background pane for an unreadable focused app.
            // Only an event for this exact input-focused app window can fill a missing root.
            val match = if (window.focused && window === eventWindow) event?.packageName else null
            return activePackage(window, match)
        }
    }
    return activePackage(null)
}
