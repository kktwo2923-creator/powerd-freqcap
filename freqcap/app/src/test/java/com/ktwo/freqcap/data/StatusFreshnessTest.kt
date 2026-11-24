package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Test

/** 新鲜度是 App 侧概念：只看“最近一次成功读取距今多久”，与引擎是否 alive 无关。 */
class StatusFreshnessTest {

    @Test
    fun unknownWithoutAnySuccess() {
        assertEquals(Freshness.Unknown, StatusFreshness.of(nowMs = 1_000_000L, fetchedAtMs = 0L))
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
        assertEquals(Freshness.Fresh, StatusFreshness.of(now, now - StatusFreshness.MAX_AGE_MS))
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
    fun clockGoingBackwardsIsTreatedAsFresh() {
        val now = 1_000_000L
        assertEquals(Freshness.Fresh, StatusFreshness.of(now, now + 5_000L))
    }
}
