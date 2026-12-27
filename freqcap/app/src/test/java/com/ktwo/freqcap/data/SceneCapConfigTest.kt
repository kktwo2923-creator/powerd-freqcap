package com.ktwo.freqcap.data

import com.ktwo.freqcap.util.Fmt
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class SceneCapConfigTest {
    @Test
    fun parsesAndNormalizesFiveRealFrequencyColumns() {
        assertTrue(SceneCapConfig.isKey("SCENE_MEDIA_CAP"))
        assertEquals(listOf(1800000L, 0L, 1200000L, 600000L, 500000000L),
            SceneCapConfig.parse("1800000,0,1200000,600000,500000000"))
        assertEquals("1800000,0,1200000,600000,500000000",
            SceneCapConfig.normalize(" 1800000, 0,1200000,600000,500000000 "))
        assertEquals(null, SceneCapConfig.normalize("1,2,3"))
        assertEquals(null, SceneCapConfig.normalize("1,2,3,4,-5"))
    }

    @Test fun rejectsMalformedRowsAsAUnit() {
        for (bad in listOf("1,2,3,4", "1,2,3,4,5,6", "1,2,3,4,+1", "1,2,3,4,10000000000")) {
            assertEquals(null, SceneCapConfig.normalize(bad))
            assertEquals(List(5) { 0L }, SceneCapConfig.parse(bad))
        }
        assertEquals(0L, Fmt.sceneFrequencyHz(listOf(300000000L), 100000000L))
    }

    @Test fun automaticPreviewUsesSoCRowNotGlobal() {
        val conf = mapOf("KTU_SOC_LAYOUT" to "1", "APP_CAP_MEDIA" to "41,44,47,53,32",
            "CPU_PCT_BIG" to "58", "SCENE_MEDIA_PCT" to "100", "SCENE_STATIC_PCT" to "30", "GPU_PCT" to "42")
        assertEquals(41, SceneCapConfig.automaticPercent(conf, "MEDIA", 0))
        assertEquals(53, SceneCapConfig.automaticPercent(conf, "MEDIA", 3))
        assertEquals(32, SceneCapConfig.automaticPercent(conf, "MEDIA", 4))
        assertEquals(17, SceneCapConfig.automaticPercent(conf, "STATIC", 0))
        assertEquals(42, SceneCapConfig.automaticPercent(conf, "STATIC", 4))
        assertEquals(58, SceneCapConfig.automaticPercent(conf, "MUSIC", 0))
    }

    @Test fun fullScaleIsNotTheLastRegularBin() {
        val cpu = CpuCluster("policy6", 1, "big", "6-7", 58, 4396800,
            listOf(768000, 1747200, 2438400, 4396800), 4608000)
        assertEquals(1747200L, Fmt.sceneCapKhz(cpu, 41, 100))
        assertEquals(4396800L, Fmt.sceneFrequencyKhz(cpu, 4396800))
        assertEquals(4608000L, Fmt.sceneFrequencyKhz(cpu, 4608000))
        assertEquals("4608 MHz · 100%", Fmt.sceneLabel(4608000, cpu.ceilingKhz))
        assertEquals("4396.8 MHz · 95.4%", Fmt.sceneLabel(4396800, cpu.ceilingKhz))
    }

    @Test
    fun snapsActualTargetsDownToAvailableFrequency() {
        val cpu = CpuCluster("policy0", 0, "little", "0-3", 60, 1800000,
            listOf(600000, 900000, 1200000, 1800000))
        assertEquals(1200000L, Fmt.sceneFrequencyKhz(cpu, 1300000))
        assertEquals(0L, Fmt.sceneFrequencyKhz(cpu, 0))
        assertEquals(600000000L, Fmt.sceneFrequencyHz(listOf(300000000, 600000000, 900000000), 800000000))
        assertEquals(0L, Fmt.sceneFrequencyHz(emptyList(), 800000000))
    }
}
