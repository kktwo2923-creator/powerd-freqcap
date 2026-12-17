package com.ktwo.freqcap.data

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class EnergyTest {
    private fun fixture(name: String) = requireNotNull(javaClass.getResourceAsStream("/$name.json"))
        .bufferedReader().use { it.readText() }
    private val saved = mapOf("INTERVAL" to "3", "LIMIT_MODE" to "smart", EM_KEY to "off", PASSIVE_KEY to "0")
    private fun topology(plan: EnergyPlan) = Clusters(plan.policies.mapIndexed { i,c ->
        CpuCluster(c.policy, i, "big", "", 60, c.points.lastOrNull()?.khz ?: 0L, c.points.map { it.khz })
    })
    private val live = """{"status_schema":2,"module_version_code":1413,"alive":1,"paused":0,"state":"running",
        "limit_mode":"smart","scene":"interactive","screen":"on","fg":"com.test.normal","runtime_sample":"current",
        "sampled_at_boottime_ms":5000,"sample_interval_sec":3,"em_mode":"observe","em_ready":1,
        "em_candidates":1,"em_selected":0,"passive_state":"paired","passive_windows":4,"passive_system_uw":1440000,
        "passive_pair":{"policy":0,"low_khz":400000,"high_khz":800000,"low_system_uw":1728000,"high_system_uw":1440000}}"""

    @Test fun priorModuleCannotActivateAnUnknownFeature() {
        assertFalse(EnergyOptions.read(1410,saved).supported)
        assertFalse(EnergyOptions.read(1413,saved-EM_KEY).supported)
        assertNull(EnergyOptions.read(1412,saved).passive)
        assertFalse(energyWritePermitted(1411,saved,EM_KEY,"observe",null,null))
        assertFalse(energyWritePermitted(1413,saved,EM_KEY,"invalid",null,null))
    }
    @Test fun nativeSnapshotsMatchAcrossBothVersions() {
        val a = EnergyPlan.parse(fixture("em1412"),1412)
        val b = EnergyPlan.parse(fixture("em1413"),1413)
        assertEquals(2,b.ready)
        assertEquals(53,b.policies.sumOf { it.eligible.size })
        assertEquals(a.policies.map { it.points }, b.policies.map { it.points })
        assertEquals(4608000L, b.policies.last().emMaxKhz)
        assertEquals(4396800L,b.policies.last().eligible.last().khz)
        assertEquals(listOf(1228800L,2227200L,2899200L,3187200L), b.policies.first().references)
    }
    @Test fun rejectUnknownOrWritableInputs() {
        val raw = fixture("em1413")
        for ((key,value) in mapOf("source" to "demo", "measured" to true, "writes" to true,
            "schema" to 8, "ready" to 4, "configured" to "yes")) {
            val bad = JSONObject(raw).put(key,value).toString()
            assertTrue(runCatching { EnergyPlan.parse(bad,1413) }.isFailure)
        }
        val bad = JSONObject(raw)
        bad.getJSONArray("cpu").getJSONObject(0).put("pol","policy6")
        assertTrue(runCatching { EnergyPlan.parse(bad.toString(),1413) }.isFailure)
    }
    @Test fun badClusterIsIsolatedAndCannotAuthorizeWrites() {
        val j = JSONObject(fixture("em1413"))
        j.getJSONArray("cpu").getJSONObject(0).getJSONObject("reference_khz").put("eco",384000)
        val p = EnergyPlan.parse(j.toString(),1413)
        assertEquals(1,p.ready); assertTrue(p.policies.first().malformed)
        assertFalse(energyWritePermitted(1413,saved,EM_KEY,"apply",p,topology(p)))
    }
    @Test fun scaledAndMilliwattFormsAndTiedReferences() {
        for (abi in listOf("freq_uw","freq_mw")) {
            val j = JSONObject(fixture("em1413")); val rows=j.getJSONArray("cpu"); rows.remove(1);j.put("ready",1)
            val r=rows.getJSONObject(0)
            r.put("abi",abi).put("capacity_source","cpu_capacity_scaled").put("em_max_khz",1000000)
                .put("cost_basis","power_times_fmax_over_frequency").put("inefficient_source",if(abi=="freq_mw") "computed" else "kernel")
                .put("points",JSONArray("[[600000,614,61000,101666,0],[700000,716,77000,110000,0],[800000,819,96000,120000,0],[1000000,1024,150000,150000,0]]"))
                .put("usable",4).put("regular",4).put("reference_khz",JSONObject("""{"eco":600000,"balanced":600000,"performance":800000,"fast":1000000}"""))
            assertEquals(1,EnergyPlan.parse(j.toString(),1413).ready)
            r.getJSONArray("points").getJSONArray(0).put(3,101665)
            assertEquals(0,EnergyPlan.parse(j.toString(),1413).ready)
        }
    }
    @Test fun applyRequiresSmartTopologyAndRegularTable() {
        val p=EnergyPlan.parse(fixture("em1413"),1413); val cl=topology(p)
        assertTrue(energyWritePermitted(1413,saved,EM_KEY,"apply",p,cl))
        assertFalse(energyWritePermitted(1413,saved,EM_KEY,"apply",p,Clusters(cl.cpu.drop(1))))
        assertFalse(energyWritePermitted(1413,saved+("LIMIT_MODE" to "advanced"),EM_KEY,"apply",p,cl))
        assertFalse(energyWritePermitted(1413,saved+("INTERVAL" to "6"),EM_KEY,"observe",p,cl))
        assertFalse(energyWritePermitted(1413,saved,EM_KEY,"apply",null,null))
    }
    @Test fun disablingNeedsNeitherTableNorSmartMode() {
        val s=saved+mapOf(EM_KEY to "apply", PASSIVE_KEY to "1", "LIMIT_MODE" to "off")
        assertTrue(energyWritePermitted(1413,s,EM_KEY,"off",null,null))
        assertTrue(energyWritePermitted(1413,s,PASSIVE_KEY,"0",null,null))
        assertFalse(energyWritePermitted(1412,s,PASSIVE_KEY,"0",null,null))
    }
    @Test fun passiveRequiresExplicitCapabilityAndMissingModel() {
        val s=saved+(EM_KEY to "observe"); val p=EnergyPlan.parse(fixture("missing"),1413)
        assertEquals(0,p.ready);assertFalse(energyWritePermitted(1413,s,PASSIVE_KEY,"1",p,topology(p)))
        val valid = topology(EnergyPlan.parse(fixture("em1413"),1413))
        assertTrue(energyWritePermitted(1413,s,PASSIVE_KEY,"1",p,valid))
        assertFalse(energyWritePermitted(1412,s,PASSIVE_KEY,"1",p,topology(p)))
        val full=EnergyPlan.parse(fixture("em1413"),1413)
        assertFalse(energyWritePermitted(1413,s,PASSIVE_KEY,"1",full,topology(full)))
    }
    @Test fun measurementsExpireAndNeverBecomePredictions() {
        val s=Status.parse(live)
        val e=evaluateTelemetry(s,5100,5100).liveStatus?.energy
        assertEquals(1,e?.candidates); assertEquals(0,e?.selected)
        assertEquals(1728000,e?.passive?.pair?.lowUw); assertEquals(1440000,e?.passive?.pair?.highUw)
        assertNull(evaluateTelemetry(s,18000,18000).liveStatus?.energy)
        for (k in listOf("alive","paused","runtime_sample","limit_mode","status_schema")) {
            val j=JSONObject(live);j.remove(k);assertNull(Status.parse(j.toString()).energy)
        }
        assertNull(Status.parse(JSONObject(live).put("em_selected",1).toString()).energy)
        assertNull(Status.parse(JSONObject(live).put("module_version_code",1412).toString()).energy?.passive)
        assertNull(Status.parse(JSONObject(live).put("passive_windows",3).toString()).energy?.passive)
        assertNull(Status.parse(JSONObject(live).put("passive_system_uw",-1).toString()).energy?.passive)
        assertNull(Status.parse(JSONObject(live).put("scene","game").toString()).energy?.passive)
    }
}
