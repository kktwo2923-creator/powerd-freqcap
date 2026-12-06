package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class TelemetryDisplayTest {
    private val legacy = Status.parse("""{"state":"game","alive":1,"pid":"1234","last_seen":"1000","scene":"game","limit_mode":"advanced"}""")

    private fun current(interval: Int = 3, stamp: Long = 1000) = Status.parse("""
        {"status_schema":2,"runtime_sample":"current","state":"running","alive":1,"pid":"111","core_version":"1.4.4",
         "sampled_at_boottime_ms":$stamp,"sample_interval_sec":$interval,"last_seen":"20000",
         "configured_mode":"advanced","limit_mode":"smart","gpu_current_hz":191000000,"gpu_cap_hz":900000000,
         "cpu":[{"pol":"policy0","current_khz":691200,"max_khz":1113600,"target_khz":1555200,"cap_state":"yielded"},
         {"pol":"policy6","current_khz":-1,"cap_state":"unavailable"},{"pol":"bad","current_khz":77}]}
    """.trimIndent())

    @Test
    fun repeatedSuccessfulReadsDoNotRenewAnOldSample() {
        for (now in listOf(25_000L, 26_000L, 27_000L)) {
            val s = evaluateTelemetry(legacy, elapsedRealtimeMs = now, uptimeMs = now)
            assertEquals(Freshness.Stale, s.freshness)
            assertEquals(now - 1000L, s.ageMs)
            assertNull(s.liveStatus)
            assertNull(s.runtimeMode)
            assertFalse(s.statusOk)
        }
    }

    @Test
    fun usesCorrectClocksAcrossDeviceSuspend() {
        assertEquals(Freshness.Fresh, evaluateTelemetry(legacy, 750_000, 1500).freshness)
        assertEquals(Freshness.Stale, evaluateTelemetry(current(), 750_000, 1500).freshness)
        assertEquals(Freshness.Fresh, evaluateTelemetry(current(stamp = 743_000), 750_000, 1500).freshness)
    }

    @Test
    fun longRealIntervalDoesNotFalseExpireAndOverridesAppDraft() {
        val sample = current(interval = 60)
        assertEquals(Freshness.Fresh, evaluateTelemetry(sample, 65_000, 200, 1).freshness)
        assertEquals(Freshness.Fresh, evaluateTelemetry(sample, 66_000, 200, 1).freshness)
        assertEquals(Freshness.Stale, evaluateTelemetry(sample, 66_001, 200, 1).freshness)
        assertEquals(12_000L, StatusFreshness.windowMs(61))
    }

    @Test
    fun waitingStopAndUnknownNeverExposeHistoricalFields() {
        val sample = current()
        val waiting = evaluateTelemetry(sample.copy(runtimeSample = RuntimeSample.Waiting), 1001, 500)
        assertEquals(RuntimeSample.Waiting, waiting.runtimeSample)
        assertNull(waiting.liveStatus)
        val stopped = sample.copy(alive = false, runtimeSample = RuntimeSample.Stopped)
        assertEquals(RuntimeSample.Stopped, evaluateTelemetry(stopped, 1001, 500).runtimeSample)
        assertNull(evaluateTelemetry(stopped, 1001, 500).runtimeMode)
        assertEquals(LimitMode.Off, evaluateTelemetry(stopped.copy(configuredMode = LimitMode.Off), 1001, 500).runtimeMode)
        assertEquals(Freshness.Unknown, evaluateTelemetry(sample.copy(hasAlive = false), 1001, 500).freshness)
        assertEquals(Freshness.Unknown, evaluateTelemetry(sample, 999, 500).freshness)
        assertFalse(evaluateTelemetry(Status.parse("{}"), 1001, 500).statusOk)
    }

    @Test
    fun currentMaximumAndTargetStayIndependent() {
        val t = evaluateTelemetry(current(), 1001, 999999)
        assertTrue(t.statusOk)
        assertEquals(LimitMode.Basic, t.configuredMode)
        assertEquals(LimitMode.Advanced, t.runtimeMode)
        val s = t.liveStatus
        assertNotNull(s)
        assertEquals(listOf(CpuSample("policy0", 691200, 1113600, 1555200, CpuCapState.Yielded),
            CpuSample("policy6", 0, 0, 0, CpuCapState.Unavailable)), s!!.cpu)
        assertEquals(191000000L, s.gpuCurrentHz)
        assertEquals(900000000L, s.gpuCapHz)
    }
}
