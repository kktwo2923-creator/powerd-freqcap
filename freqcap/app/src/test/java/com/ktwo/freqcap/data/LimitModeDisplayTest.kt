package com.ktwo.freqcap.data

import com.ktwo.freqcap.util.Fmt
import org.junit.Assert.assertEquals
import org.junit.Test

class LimitModeDisplayTest {
    @Test
    fun existingSceneValuesMapToLimitAndSmartHasOwnWireValue() {
        assertEquals(listOf("advanced", "smart", "off"), LimitMode.entries.map { it.wireValue })
        assertEquals(listOf("限频", "智能", "关闭限频"), LimitMode.entries.map { Fmt.modeText(it) })
        for (saved in listOf("basic", "advanced", "scene")) assertEquals(LimitMode.Basic, LimitMode.fromWire(saved))
        assertEquals(LimitMode.Advanced, LimitMode.fromWire("smart"))
        assertEquals("未知", Fmt.modeText(null))
    }

    @Test
    fun homeKeepsConfiguredAndRunningLabelsIndependent() {
        val status = Status.parse("""
            {"status_schema":2,"runtime_sample":"current","state":"running","alive":1,
             "configured_mode":"smart","limit_mode":"advanced","sampled_at_boottime_ms":1000}
        """.trimIndent())
        val sample = evaluateTelemetry(status, elapsedRealtimeMs = 1001, uptimeMs = 1001)
        assertEquals("智能", Fmt.modeText(sample.configuredMode))
        assertEquals("限频", Fmt.modeText(sample.runtimeMode))
    }
}
