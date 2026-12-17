package com.ktwo.freqcap.data

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class EnergyCompatTest {
    private val saved = mapOf("INTERVAL" to "3", "LIMIT_MODE" to "smart", EM_KEY to "observe", PASSIVE_KEY to "0")
    private fun missing() = JSONObject(requireNotNull(javaClass.getResourceAsStream("/missing.json"))
        .bufferedReader().use { it.readText() }).put("configured", "observe")
    private fun plan(low: String = "[900000,1000000]") = EnergyPlan.parse(missing().put("compat_khz",
        JSONObject().put("policy0",JSONArray(low)).put("policy6",JSONArray("[1200000,1500000]"))).toString(),1414)
    private fun topology(lo: Long = 900000L) = Clusters(listOf(
        CpuCluster("policy0",0,"little","0-5",60,1000000L,listOf(lo,1000000L)),
        CpuCluster("policy6",1,"big","6-7",44,1500000L,listOf(1200000L,1500000L))))

    @Test fun neverMapsCompatToNativeOrUnlocksAnOldModule() {
        val p=plan(); val t=topology()
        assertEquals(0,p.ready); assertEquals(1,p.compatCount(t))
        assertFalse(energyWritePermitted(1414,saved,EM_KEY,"apply",p,t))
        assertTrue(energyBlockReason(1414,saved,EM_KEY,"apply",p,t)!!.contains("兼容应用"))
        assertTrue(energyWritePermitted(1414,saved,EM_KEY,"compat",p,t))
        assertNull(energyBlockReason(1414,saved,EM_KEY,"compat",p,t))
        assertFalse(energyWritePermitted(1413,saved,EM_KEY,"compat",p,t))
        assertFalse(EnergyOptions.read(1413,saved+(EM_KEY to "compat")).supported)
        assertTrue(energyWritePermitted(1414,saved,PASSIVE_KEY,"1",p,t))
    }
    @Test fun rejectMismatchedOrUnsafeTables() {
        assertFalse(energyWritePermitted(1414,saved,EM_KEY,"compat",plan(),topology(910000)))
        assertFalse(energyWritePermitted(1414,saved,EM_KEY,"compat",plan("[890000,1000000]"),topology(890000)))
        for (row in listOf("[]","[900000,900000]","[1000000,900000]","[1,2]"))
            assertTrue(runCatching { plan(row) }.isFailure)
        val no = EnergyPlan.parse(missing().toString(),1414)
        assertFalse(energyWritePermitted(1414,saved,PASSIVE_KEY,"1",no,topology()))
    }
    @Test fun eachBlockedTapHasAnActionableExplanation() {
        val p=plan();val t=topology()
        for ((k,v,word) in listOf(Triple("INTERVAL","6","间隔"), Triple("LIMIT_MODE","advanced","智能"), Triple(EM_KEY,"compat","已保存"))) {
            assertTrue(energyBlockReason(1414,saved+(k to v),EM_KEY,"compat",p,t)!!.contains(word))
        }
        assertTrue(energyBlockReason(1414,saved,EM_KEY,"apply",null,t)!!.contains("刷新"))
        assertTrue(energyBlockReason(1413,saved,EM_KEY,"compat",p,t)!!.contains("1414"))
    }
    @Test fun telemetrySeparatesEstimatesSelectionsAndHistory() {
        val j=JSONObject("""{"status_schema":2,"module_version_code":1414,"alive":1,"paused":0,"state":"running",
        "limit_mode":"smart","scene":"interactive","screen":"on","fg":"com.test.normal","runtime_sample":"current",
        "sampled_at_boottime_ms":5000,"sample_interval_sec":3,"em_mode":"compat","em_ready":0,
        "em_candidates":0,"em_selected":0,"compat_ready":2,"compat_candidates":1,"compat_selected":1,
        "em_reason":"selected","em_streak":3,"passive_state":"warming","passive_windows":0,"passive_system_uw":-1,
        "passive_elapsed_sec":12,"passive_samples":4,"passive_age_sec":27,"passive_recent_uw":1440000}""")
        fun now() = Status.parse(j.toString()).energy
        val e=checkNotNull(now());assertEquals(1,e.compatSelected);assertEquals(0,e.selected)
        assertEquals(1440000,e.recentUw);assertEquals(12,e.elapsedSec);assertNull(e.passive?.systemUw)
        j.put("passive_age_sec",301);assertNull(now()?.recentUw)
        j.put("em_mode","observe");assertNull(now())
        j.put("compat_selected",0);assertNotNull(now())
        j.put("module_version_code",1413).put("em_mode","compat");assertNull(now())
    }
}
