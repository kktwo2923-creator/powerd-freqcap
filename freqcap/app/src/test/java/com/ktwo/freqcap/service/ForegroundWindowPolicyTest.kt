package com.ktwo.freqcap.service

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ForegroundWindowPolicyTest {
    private val old = ForegroundWindow(1, "com.example.oldapp", focused = true, area = 1_000)
    private val new = ForegroundWindow(2, "com.example.newapp", focused = false, area = 100)

    @Test fun windowStateEventBeatsStaleFocusedSnapshot() {
        val event = ForegroundWindowEvent(new.id, new.packageName!!)
        assertEquals(new.packageName, selectForegroundPackage(event, listOf(old, new), emptySet(), false))
        assertEquals(new.packageName, selectForegroundPackage(event, listOf(old), emptySet(), false))
    }

    @Test fun knownNonApplicationOrMismatchedWindowDoesNotOverrideFocus() {
        val nonApp = ForegroundWindow(3, null, focused = false, area = 0, isApplication = false)
        val windows = listOf(old, nonApp)
        assertEquals(old.packageName, selectForegroundPackage(
            ForegroundWindowEvent(nonApp.id, "com.example.overlay"), windows, emptySet(), false,
        ))
        assertEquals(old.packageName, selectForegroundPackage(
            ForegroundWindowEvent(old.id, "com.example.other"), windows, emptySet(), false,
        ))
    }

    @Test fun actualInputFocusBeatsLargerWindowAndFocusProbeDoesNotGuess() {
        val samples = listOf(old.copy(focused = false), new.copy(focused = true))
        assertEquals(new.packageName, selectForegroundPackage(null, samples, emptySet(), true))
        assertEquals(new.packageName, selectForegroundPackage(null, samples, emptySet(), false))
        val unfocused = samples.map { it.copy(focused = false) }
        assertNull(selectForegroundPackage(null, unfocused, emptySet(), true))
        assertEquals(old.packageName, selectForegroundPackage(null, unfocused, emptySet(), false))
    }

    @Test fun systemUiAndInstalledImeDoNotReplaceAppButLauncherIsReported() {
        val ime = setOf("com.example.keyboard")
        val launcher = ForegroundWindow(5, "com.oplus.launcher", focused = false, area = 1_000)
        val windows = listOf(
            ForegroundWindow(3, "com.coloros.systemui", focused = true, area = 2_000),
            ForegroundWindow(4, "com.example.keyboard", focused = true, area = 3_000),
            launcher,
        )
        assertEquals(launcher.packageName, selectForegroundPackage(
            ForegroundWindowEvent(4, "com.example.keyboard"), windows, ime, false,
        ))
        assertNull(selectForegroundPackage(null, windows.dropLast(1), ime, false))
    }

    @Test fun focusProbeReadsOnlyTheFocusedWindowNotTheLargerSplitPane() {
        val larger = old.copy(focused = false)
        val focused = new.copy(focused = true)
        val visited = mutableListOf<Int>()
        val result = selectForegroundPackage(null, listOf(larger, focused), emptySet(), true, maxRootReads = 2) {
            visited.add(it.id)
            it.packageName
        }
        assertEquals(focused.packageName, result)
        assertEquals(listOf(focused.id), visited)
    }

    @Test fun anUnavailableRootDoesNotTurnAnEventIntoAConfirmedWindow() {
        val lost = ForegroundWindowEvent(new.id, new.packageName!!)
        val overlay = ForegroundWindow(3, "com.android.systemui", focused = true, area = 2_000)
        val visited = mutableListOf<Int>()
        val result = selectForegroundPackage(lost, listOf(old, new, overlay), emptySet(), false, maxRootReads = 2) {
            visited.add(it.id)
            if (it.id == new.id) null else it.packageName
        }
        assertNull(result)
        assertEquals(listOf(new.id, overlay.id), visited)
        assertEquals(old.packageName, selectForegroundPackage(lost, listOf(old, new.copy(packageName = null)), emptySet(), false))
        assertNull(selectForegroundPackage(lost, emptyList(), emptySet(), false))
    }

    @Test fun emptyWindowListUsesOnlyAnIndependentActiveRoot() {
        val hint = ForegroundWindowEvent(3, "com.test.other")
        fun choose(id: Int, pkg: String) = selectForegroundPackage(hint, emptyList(), setOf("com.test.ime"),
            false, 2, readActiveRoot = { id to pkg })
        assertEquals(old.packageName, choose(1, old.packageName!!))
        assertNull(choose(2, "com.test.ime"))
        assertNull(choose(3, "com.android.systemui"))
        assertNull(choose(-1, "com.test.game"))
        assertNull(choose(2, "com.test.bad:remote"))
        assertNull(selectForegroundPackage(hint, emptyList(), emptySet(), false, 0, { error("budget") }))
    }

    @Test fun missingFocusedRootNeverFallsThroughToTheOtherSplitPane() {
        var reads = 0
        val broken = old.copy(packageName = null)
        val result = selectForegroundPackage(null, listOf(broken, new), emptySet(), false, 2,
            readActiveRoot = { reads++; old.id to old.packageName!! }) {
            reads++
            assertEquals(old.id, it.id)
            null
        }
        assertEquals(old.packageName, result)
        assertEquals(2, reads)
        assertNull(selectForegroundPackage(null, listOf(broken, new), emptySet(), false))
        assertNull(selectForegroundPackage(null, listOf(broken, new), emptySet(), false, 2,
            { new.id to new.packageName!! }))
    }

    @Test fun unreadableRootNeedsMatchingInputFocusAndNoContradictoryActiveRoot() {
        val broken = old.copy(packageName = null)
        val event = ForegroundWindowEvent(old.id, old.packageName!!)
        assertEquals(old.packageName, selectForegroundPackage(event, listOf(broken), emptySet(), false, 2, { null }))
        assertNull(selectForegroundPackage(event, listOf(broken.copy(focused = false)), emptySet(), false, 2, { null }))
        assertNull(selectForegroundPackage(event, listOf(broken), emptySet(), false, 2, { 2 to "com.test.other" }))
        assertEquals("com.test.other", selectForegroundPackage(event, listOf(broken), emptySet(), false, 2,
            { old.id to "com.test.other" }))
    }

    @Test fun preferFocusThenActiveWithoutExtraBinderCalls() {
        val active = new.copy(active = true)
        val other = old.copy(focused = false)
        assertEquals(old.packageName, selectForegroundPackage(null, listOf(old, active), emptySet(), false, 2,
            { error("unexpected active query") }))
        assertEquals(new.packageName, selectForegroundPackage(null, listOf(other, active), emptySet(), false, 2,
            { error("unexpected active query") }))
        assertNull(selectForegroundPackage(null, listOf(active.copy(isApplication = false)), emptySet(), false, 2,
            { new.id to new.packageName!! }))
    }

    @Test fun payloadIsADottedAndroidPackageNotAProcessOrPath() {
        assertTrue(isForegroundPackage("com.example2.main_app", emptySet()))
        for (value in listOf(
            "android", "com.android.intentresolver", "com.example:remote", "com.1bad", "com.example.",
            "com.example\ncom.other", "com/example", "com." + "a".repeat(252),
        )) {
            assertFalse(value, isForegroundPackage(value, emptySet()))
        }
        assertNull(selectForegroundPackage(null, emptyList(), emptySet(), false))
    }
}
