package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class CpuConfigEstimateTest {
    private val saved = mapOf("CPU_PCT_LITTLE" to "60", "CPU_PCT_BIG" to "44")
    private val topology = Clusters(listOf(
        CpuCluster("policy0", 0, "little", "0-5", 60, 3_110_400,
            listOf(1_555_200, 1_860_000, 3_110_400)),
        CpuCluster("policy6", 1, "big", "6-7", 44, 4_800_000,
            listOf(1_382_400, 2_100_000, 4_800_000)),
    ))
    private val status = Status.parse("""{
        "status_schema":2,"runtime_sample":"current","alive":1,"state":"running",
        "sampled_at_boottime_ms":1000,"sample_interval_sec":3,
        "cpu":[
          {"pol":"policy0","current_khz":691200,"max_khz":1555200,"target_khz":1555200,"cap_state":"active"},
          {"pol":"policy6","current_khz":999000,"max_khz":1382400,"target_khz":1382400,"cap_state":"active"}
        ]
    }""")

    @Test fun savedCapIsNotThePostSceneTargetOrNodeReadback() {
        val rows = CpuConfigEstimate.overview(saved, topology, evaluateTelemetry(status, 1001, 1001))
        assertEquals(listOf("policy0", "policy6"), rows.map { it.pol })
        assertEquals(listOf(1_860_000L, 2_100_000L), rows.map { it.configuredKhz })
        assertEquals(listOf(60, 44), rows.map { it.configuredPct })
        assertEquals(listOf(1_555_200L, 1_382_400L), rows.map { it.sceneTargetKhz })
        assertEquals(listOf(1_555_200L, 1_382_400L), rows.map { it.nodeMaxKhz })
        assertEquals(691_200L, rows[0].currentKhz)
        assertFalse(rows[0].configuredFromCore)
    }

    @Test fun staleWaitingAndStoppedDoNotReuseLiveValues() {
        val stale = CpuConfigEstimate.overview(saved, topology, evaluateTelemetry(status, 30_000, 30_000))
        assertEquals(1_860_000L, stale[0].configuredKhz)
        assertNull(stale[0].sceneTargetKhz)
        assertNull(stale[0].nodeMaxKhz)
        assertNull(stale[0].currentKhz)
        for (runtime in listOf(RuntimeSample.Waiting, RuntimeSample.Stopped)) {
            val snapshot = evaluateTelemetry(
                status.copy(runtimeSample = runtime, alive = runtime != RuntimeSample.Stopped), 1001, 1001)
            val row = CpuConfigEstimate.overview(saved, topology, snapshot)[0]
            assertNull(row.sceneTargetKhz)
            assertNull(row.nodeMaxKhz)
            assertEquals(1_860_000L, row.configuredKhz)
        }
    }

    @Test fun missingOrUnmappedTopologyNeverGuessesOtherClustersConfiguration() {
        val missing = CpuConfigEstimate.overview(saved, null, evaluateTelemetry(status, 1001, 1001))
        assertEquals(2, missing.size)
        assertNull(missing[0].configuredKhz)
        val unknown = topology.copy(cpu = listOf(topology.cpu[0].copy(key = "other")))
        assertNull(CpuConfigEstimate.capKhz(unknown.cpu[0], saved))
        assertNull(CpuConfigEstimate.capKhz(topology.cpu[0].copy(freqs = emptyList()), saved))
        assertNull(CpuConfigEstimate.capKhz(topology.cpu[0], saved + ("CPU_PCT_LITTLE" to "bad")))
    }

    @Test fun optionalCoreConfiguredKhzFallsBackOnlyWithFreshStatus() {
        val withReported = Status.parse("""{
            "status_schema":2,"runtime_sample":"current","alive":1,"sampled_at_boottime_ms":1000,
            "cpu":[{"pol":"policy9","target_khz":1382400,"configured_khz":2100000},
                   {"pol":"policy10","configured_khz":-1}]
        }""")
        val fresh = CpuConfigEstimate.overview(emptyMap(), null, evaluateTelemetry(withReported, 1001, 1001))
        assertEquals(2_100_000L, fresh[0].configuredKhz)
        assertTrue(fresh[0].configuredFromCore)
        assertNull(fresh[1].configuredKhz)
        val stale = CpuConfigEstimate.overview(emptyMap(), null, evaluateTelemetry(withReported, 30_000, 30_000))
        assertTrue(stale.isEmpty())
    }
}
