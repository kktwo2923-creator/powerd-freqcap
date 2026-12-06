package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Test

/** 只对同一时钟基准上的守护采样时间计龄。 */
class StatusFreshnessTest {

    @Test
    fun unknownWithoutAnySuccess() {
        assertEquals(Freshness.Unknown, StatusFreshness.of(nowMs = 1_000_000L, sampledAtMs = 0L))
    }

    @Test
    fun freshAtZeroAge() {
        val now = 1_000_000L
        assertEquals(Freshness.Fresh, StatusFreshness.of(now, now))
    }

    @Test
    fun freshJustBeforeWindow() {
        val now = 1_000_000L
        assertEquals(Freshness.Fresh, StatusFreshness.of(now, now - 11_999L))
    }

    @Test
    fun freshAtBoundaryIsInclusive() {
        val now = 1_000_000L
        assertEquals(Freshness.Fresh, StatusFreshness.of(now, now - StatusFreshness.MIN_WINDOW_MS))
    }

    @Test
    fun staleAfterWindow() {
        val now = 1_000_000L
        assertEquals(Freshness.Stale, StatusFreshness.of(now, now - 12_001L))
    }

    @Test
    fun customWindowIsRespected() {
        val now = 1_000_000L
        assertEquals(Freshness.Stale, StatusFreshness.of(now, now - 3_000L, maxAgeMs = 2_000L))
    }

    @Test
    fun futureProducerTimeCannotBeFresh() {
        val now = 1_000_000L
        assertEquals(Freshness.Unknown, StatusFreshness.of(now, now + 5_000L))
    }
}
