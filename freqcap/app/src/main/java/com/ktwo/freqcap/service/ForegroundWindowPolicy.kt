package com.ktwo.freqcap.service

internal data class ForegroundWindowEvent(val windowId: Int, val packageName: String)

internal data class ForegroundWindow(
    val id: Int,
    val packageName: String?,
    val focused: Boolean,
    val area: Long,
    val isApplication: Boolean = true,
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
    readPackage: (ForegroundWindow) -> String? = { it.packageName },
): String? {
    var remaining = maxRootReads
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
        .filter { it.isApplication && (it.focused || (!focusedOnly && it.area > 0)) }
        .sortedWith(compareByDescending<ForegroundWindow> { it.focused }.thenByDescending { it.area })
    for (window in candidates) {
        val pkg = if (window === eventWindow) eventWindowPackage else {
            if (remaining == 0) continue
            remaining--
            readPackage(window)
        }
        if (pkg != null && isForegroundPackage(pkg, imePackages)) return pkg
    }
    return null
}
