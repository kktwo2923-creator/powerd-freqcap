package com.ktwo.freqcap.service

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ForegroundPollerTest {
    private val first = ForegroundWindowEvent(1, "com.test.first")
    private val second = ForegroundWindowEvent(2, "com.test.second")

    private class Loop : ForegroundPoller.Timer {
        var time = 0L
        var callback: Runnable? = null
        var due = Long.MAX_VALUE
        var acceptsWork = true
        val work = mutableListOf<ForegroundPoller.Request>()
        val hints = mutableListOf<String?>()
        var timeouts = 0
        val poller = ForegroundPoller({ time }, this, { request ->
            acceptsWork.also { if (it) work.add(request) }
        }, { hints.add(it) }, { timeouts++ })

        override fun arm(callback: Runnable, delayMs: Long) {
            check(this.callback == null)
            this.callback = callback
            due = time + delayMs
        }

        override fun cancel(callback: Runnable) {
            if (this.callback === callback) {
                this.callback = null
                due = Long.MAX_VALUE
            }
        }

        fun advance(timeMs: Long) {
            check(timeMs >= time)
            while (due <= timeMs) {
                time = due
                val block = checkNotNull(callback)
                callback = null
                due = Long.MAX_VALUE
                block.run()
            }
            time = timeMs
        }
    }

    @Test fun blockedWindowQueryWithdrawsHintAndDoesNotAccumulateJobs() {
        val h = Loop()
        h.poller.start()
        h.poller.complete(h.work.single(), first.packageName)
        h.advance(1_000)
        val blocked = h.work.last()
        assertTrue(blocked.focusedOnly)
        repeat(500) { h.poller.signal(second) }
        h.advance(blocked.deadlineMs - 1)
        assertEquals(listOf(first.packageName), h.hints)
        h.advance(blocked.deadlineMs)
        assertNull(h.hints.last())
        assertEquals(1, h.timeouts)
        h.advance(30_000)
        assertEquals(2, h.work.size)
        h.poller.complete(blocked, first.packageName)
        assertEquals(listOf(first.packageName, null), h.hints)
        assertEquals(3, h.work.size)
        assertNull(h.work.last().event) // Old pending events cannot renew a window hint.
        h.poller.complete(h.work.last(), second.packageName)
        assertEquals(second.packageName, h.hints.last())
    }

    @Test fun screenOffAndReconnectNeverAcceptPreviousGeneration() {
        val h = Loop()
        h.poller.start()
        val previous = h.work.single()
        h.poller.stop()
        h.advance(20_000)
        assertEquals(listOf<String?>(null), h.hints)
        h.poller.start()
        assertEquals(1, h.work.size)
        h.poller.complete(previous, first.packageName)
        assertEquals(2, h.work.size)
        assertEquals(listOf<String?>(null), h.hints)
        h.poller.complete(h.work.last(), second.packageName)
        h.poller.stop()
        h.advance(40_000)
        assertEquals(listOf(null, second.packageName, null), h.hints)
        assertEquals(2, h.work.size)
        assertEquals(0, h.timeouts)
    }

    @Test fun newerWindowEventDiscardsInFlightSnapshotAndCoalescesBurst() {
        val h = Loop()
        h.poller.start()
        val previous = h.work.single()
        assertTrue(previous.canQuery(h.time))
        h.poller.signal(first)
        repeat(100) { h.poller.signal(second) }
        h.advance(100)
        assertFalse(previous.canQuery(h.time))
        h.poller.complete(previous, first.packageName)
        assertTrue(h.hints.isEmpty())
        h.advance(299)
        assertEquals(1, h.work.size)
        h.advance(300)
        val followUp = h.work.last()
        assertEquals(second, followUp.event)
        assertFalse(followUp.focusedOnly)
        h.poller.complete(followUp, second.packageName)
        assertEquals(listOf(second.packageName), h.hints)
    }

    @Test fun focusGapKeepsHintButFullProbeRequiresFreshEvidence() {
        val h = Loop()
        h.poller.start()
        h.poller.complete(h.work.single(), first.packageName)
        h.advance(1_000)
        assertTrue(h.work.last().focusedOnly)
        h.poller.complete(h.work.last(), null)
        assertEquals(listOf(first.packageName), h.hints)
        h.advance(2_000)
        assertTrue(h.work.last().refresh)
        h.poller.complete(h.work.last(), first.packageName)
        assertEquals(listOf(first.packageName, first.packageName), h.hints)
        h.advance(3_000)
        h.poller.complete(h.work.last(), null, failed = true)
        assertNull(h.hints.last())
        h.advance(4_000)
        h.poller.complete(h.work.last(), first.packageName)
        h.advance(5_000)
        h.poller.complete(h.work.last(), null)
        h.advance(6_000)
        h.poller.complete(h.work.last(), null)
        assertNull(h.hints.last())
    }

    @Test fun delayedDispatcherStillRejectsAResultPastItsDeadline() {
        val h = Loop()
        h.poller.start()
        h.poller.complete(h.work.single(), first.packageName)
        h.advance(1_000)
        val slow = h.work.last()
        h.time = slow.deadlineMs + 5 // Result callback ran before the delayed timer.
        h.poller.complete(slow, second.packageName)
        assertEquals(listOf(first.packageName, null), h.hints)
        assertEquals(1, h.timeouts)
    }

    @Test fun busySharedWorkerRetriesWithoutAnUnboundedQueue() {
        val h = Loop()
        h.acceptsWork = false
        h.poller.start()
        h.poller.signal(first)
        h.advance(999)
        assertTrue(h.work.isEmpty())
        assertTrue(h.hints.isEmpty())
        h.acceptsWork = true
        h.advance(1_000)
        assertNull(h.work.single().event)
        h.poller.complete(h.work.single(), first.packageName)
        assertEquals(listOf(first.packageName), h.hints)
    }
}
