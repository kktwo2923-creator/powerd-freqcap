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
): String? {
    // Like Kin, trust a window-state event over a snapshot still showing the old application.
    // If the snapshot already contains its window, reject system, IME and unrelated window events.
    if (event != null && isForegroundPackage(event.packageName, imePackages)) {
        val window = windows.firstOrNull { it.id == event.windowId }
        if (window == null || (window.isApplication &&
                (window.packageName == null || window.packageName == event.packageName))) {
            return event.packageName
        }
    }

    var focused: ForegroundWindow? = null
    var largest: ForegroundWindow? = null
    for (window in windows) {
        val pkg = window.packageName ?: continue
        if (!window.isApplication || !isForegroundPackage(pkg, imePackages)) continue
        if (window.focused && (focused == null || window.area > focused.area)) focused = window
        if (window.area > 0 && (largest == null || window.area > largest.area)) largest = window
    }
    // Accessibility focus is not input focus. Use isFocused (input focus), then Kin's area fallback.
    return focused?.packageName ?: if (focusedOnly) null else largest?.packageName
}
