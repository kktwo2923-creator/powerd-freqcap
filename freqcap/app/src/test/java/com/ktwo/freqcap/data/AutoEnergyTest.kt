package com.ktwo.freqcap.data

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class AutoEnergyTest {
    private val saved = mapOf("LIMIT_MODE" to "smart", "INTERVAL" to "3", EM_KEY to "observe", PASSIVE_KEY to "0")
    private fun fixture(name:String) = requireNotNull(javaClass.getResourceAsStream("/$name.json")).bufferedReader().use { it.readText() }
    private fun topology(p: EnergyPlan) = Clusters(p.policies.mapIndexed { i, d ->
        val f = p.compatKhz[d.policy] ?: d.points.map { it.khz }
        CpuCluster(d.policy, i, "little", "0", 60, f.lastOrNull() ?: 0L, f)
    })
    private fun missing() = JSONObject(fixture("missing")).put("compat_khz",JSONObject("""{"policy0":[900000,1000000],"policy6":[1200000,1500000]}"""))
    @Test fun autoIsOptInAndVersionGated() {
        val p=EnergyPlan.parse(missing().toString(),1415);val t=topology(p)
        assertEquals(EnergyMode.Observe,EnergyOptions.read(1415,saved).mode)
        assertFalse(EnergyOptions.read(1414,saved+(EM_KEY to "auto")).supported)
        assertFalse(energyWritePermitted(1414,saved,EM_KEY,"auto",p,t))
        assertTrue(energyBlockReason(1414,saved,EM_KEY,"auto",p,t)!!.contains("1415"))
        assertTrue(energyWritePermitted(1415,saved,EM_KEY,"auto",p,t))
        assertFalse(energyWritePermitted(1415,saved,EM_KEY,"apply",p,t))
        assertTrue(energyWritePermitted(1415,saved+(EM_KEY to "auto"),EM_KEY,"observe",null,null))
        assertTrue(energyWritePermitted(1415,saved+(EM_KEY to "auto")+("INTERVAL" to "60"),EM_KEY,"off",null,null))
        assertTrue(runCatching { EnergyPlan.parse(missing().put("configured","auto").toString(),1414) }.isFailure)
    }
    @Test fun autoNeedsAValidatedSourceAndSmartMode() {
        val native=EnergyPlan.parse(fixture("em1413"),1415)
        val bare=EnergyPlan.parse(fixture("missing"),1415)
        val p=EnergyPlan.parse(missing().toString(),1415);val t=topology(p)
        assertTrue(energyWritePermitted(1415,saved,EM_KEY,"auto",native,topology(native)))
        assertFalse(energyWritePermitted(1415,saved,EM_KEY,"auto",bare,t))
        assertFalse(energyWritePermitted(1415,saved,EM_KEY,"auto",p,topology(native)))
        assertFalse(energyWritePermitted(1415,saved+("LIMIT_MODE" to "advanced"),EM_KEY,"auto",p,t))
        assertFalse(energyWritePermitted(1415,saved+("INTERVAL" to "6"),EM_KEY,"auto",p,t))
        assertFalse(energyWritePermitted(1415,saved,EM_KEY,"auto",null,null))
        assertTrue(energyBlockReason(1415,saved,EM_KEY,"auto",bare,t)!!.contains("频点"))
    }
    private fun status()=JSONObject("""{"status_schema":2,"module_version_code":1415,"alive":1,"paused":0,"state":"running","limit_mode":"smart","scene":"interactive","screen":"on","fg":"com.test.gamefree","runtime_sample":"current","sampled_at_boottime_ms":5000,"sample_interval_sec":3,"em_mode":"auto","em_ready":1,"em_candidates":1,"em_selected":0,"compat_ready":1,"compat_candidates":1,"compat_selected":0,"em_reason":"stabilizing","em_streak":3,"em_auto_streak":2,"em_auto_applied":0}""")
    @Test fun stableDoesNotMeanAlreadyWritten() {
        val j=status(); fun read()=Status.parse(j.toString()).energy
        val w=checkNotNull(read());assertEquals(2,w.autoStreak);assertEquals(0,w.autoApplied);assertTrue(w.decisionText().contains("2 / 3"))
        j.put("em_selected",1);assertNull(read())
        j.put("em_auto_streak",3).put("compat_selected",1).put("em_reason","unconfirmed")
        assertEquals(0,read()!!.autoApplied);assertTrue(read()!!.decisionText().contains("回读"))
        j.put("em_auto_applied",1).put("em_reason","verified")
        assertEquals(1,read()!!.autoApplied);assertEquals(1,read()!!.selected);assertEquals(1,read()!!.compatSelected)
        j.put("em_auto_applied",3);assertNull(read())
    }
    @Test fun rejectOldStaleExemptOrInvalidEvidence() {
        for ((k,v) in listOf("em_auto_streak" to 4,"em_auto_applied" to 1,"runtime_sample" to "waiting","paused" to 1,"module_version_code" to 1414,"screen" to "off","scene" to "game","scene" to "blacklist", "fg" to "", "em_reason" to "verified")) {
            val j=status().put(k,v)
            assertNull(k,Status.parse(j.toString()).energy)
        }
        val j=status().put("scene","game").put("em_auto_streak",0).put("em_candidates",0).put("compat_candidates",0).put("em_reason","exempt")
        assertEquals(0,Status.parse(j.toString()).energy!!.autoApplied)
        assertNull(Status.parse(j.removeAlso("em_auto_applied").toString()).energy)
    }
    private fun JSONObject.removeAlso(name:String)=apply { remove(name) }
}
