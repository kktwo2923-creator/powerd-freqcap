package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class LimitCapabilitiesTest {
    @Test
    fun waltRequiresExplicitKernelCapability() {
        for (cap in listOf("", "\"walt_supported\":false,", "\"walt_supported\":\"true\",")) {
            val state = Status.parse("""{${cap}"walt_requested":true,"walt_state":"idle","gpu_supported":true}""")
            assertFalse(state.waltSupported)
            assertFalse(state.canConfigureWalt)
        }
        val state = Status.parse("""{"walt_supported":true,"walt_requested":true,"walt_state":"active","walt_active_clusters":2}""")
        assertTrue(state.canConfigureWalt)
        assertEquals(2, state.waltActiveClusters)
    }

    @Test
    fun gpuActualAndRequestedAreIndependent() {
        val state = Status.parse("""{"gpu_supported":true,"gpu_requested":true,"gpu_state":"pending","gpu_current_hz":342000000,"gpu_cap_hz":1200000000,"walt_reason":"cpu_settling"}""")
        assertEquals(true, state.gpuRequested)
        assertEquals(GpuState.Pending, state.gpuState)
        assertEquals(342000000L, state.gpuCurrentHz)
        assertEquals(1200000000L, state.gpuCapHz)
        assertEquals(WaltReason.CpuSettling, state.waltReason)
        val legacy = Status.parse("""{"gpu_result":"342 MHz","gpu_current_hz":-1}""")
        assertNull(legacy.gpuSupported)
        assertEquals("342 MHz", legacy.gpuResult)
        assertEquals(0L, legacy.gpuCurrentHz)
    }

    @Test
    fun gpuConfigDoesNotOptInOnLegacyPercentage() {
        assertEquals(GpuConfig(false, 38), GpuConfig.fromConf(mapOf("GPU_PCT" to "38")))
        assertEquals(GpuConfig(true, 70), GpuConfig.fromConf(mapOf("GPU_CAP_ENABLED" to "1", "GPU_PCT" to "101")))
    }

    @Test
    fun gpuPreviewUsesHardwareTableNotTheLiveCap() {
        val g = Clusters.parse("""{"gpu":{"supported":true,"backend":"kgsl","max_hz":1200000000,"frequencies_hz":[826000000,160000000,1200000000,826000000,902000000]}}""").gpu
        assertTrue(g.supported)
        assertEquals("kgsl", g.backend)
        assertEquals(4, g.frequenciesHz.size)
        assertEquals(826000000L, g.previewCapHz(70))
        assertNull(g.previewCapHz(1))
        assertFalse(Clusters.parse("""{"gpu":{"max":900}}""").gpu.supported)
    }
}
