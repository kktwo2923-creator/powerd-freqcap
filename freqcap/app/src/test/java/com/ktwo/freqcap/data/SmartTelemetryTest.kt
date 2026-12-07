package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class SmartTelemetryTest {
    @Test fun currentDecisionIsPartOfAnImmutableSnapshot() {
        val status = Status.parse("""{"state":"running","alive":1,"limit_mode":"smart","scene":"unknown",
            "status_schema":2,"runtime_sample":"current","sampled_at_boottime_ms":1000,"sample_interval_sec":3,
            "smart_state":"moderate","smart_cpu_pct":12,"smart_cpu_peak_pct":98,"smart_gpu_pct":-1,
            "smart_soc_mc":55000,"smart_skin_mc":171000,"smart_learning":0,"smart_alpha":500,
            "smart_confidence":0,"smart_bucket":-1,"smart_reduced_policies":2}""")
        assertEquals(SmartStage.Moderate, status.smart?.stage)
        assertEquals(12, status.smart?.cpuAveragePct)
        assertEquals(98, status.smart?.cpuPeakPct)
        assertEquals(55000, status.smart?.socMilliC)
        assertEquals(false, status.smart?.learningEnabled)
        assertEquals(2, status.smart?.reducedPolicies)
        assertNull(status.smart?.learnedBucket)
        assertNull(status.smart?.gpuPct)
        assertNull(status.smart?.skinMilliC)
        assertEquals(status.smart, status.copy().smart)
        assertEquals(status.smart, evaluateTelemetry(status, 1600, 1600).liveStatus?.smart)
        assertNull(evaluateTelemetry(status, 91000, 91000).liveStatus?.smart)
    }

    @Test fun olderUnknownForegroundIsNotMislabeledAsSystemTakeover() {
        val old = Status.parse("""{"limit_mode":"smart","scene":"unknown","smart_state":"exempt"}""")
        assertEquals(SmartStage.Waiting, old.smart?.stage)
        assertNull(old.smart?.cpuPeakPct)
        val blacklisted = Status.parse("""{"limit_mode":"smart","scene":"blacklist","fg":"com.test.app","smart_state":"exempt"}""")
        assertEquals(SmartStage.Exempt, blacklisted.smart?.stage)
        assertNull(Status.parse("""{"limit_mode":"advanced","smart_state":"light_idle"}""").smart)
        assertNull(Status.parse("""{"limit_mode":"smart","smart_state":"garbage"}""").smart)
    }
}
