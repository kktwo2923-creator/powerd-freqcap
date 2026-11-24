package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** 状态解析必须容忍后端缺字段；seq/ts 只是可选诊断信息。 */
class StatusParseTest {

    @Test
    fun parsesCoreFields() {
        val json = """{"state":"game","alive":1,"paused":0,"pid":"1234","game_pkg":"com.foo","gpu_result":"540","last_seen":"12:00","screen":"on","scene":"game","soc":"8E","engine":"sh"}"""
        val s = Status.parse(json)
        assertEquals("game", s.state)
        assertTrue(s.alive)
        assertEquals("1234", s.pid)
        assertEquals("com.foo", s.gamePkg)
        assertEquals("sh", s.engine)
    }

    @Test
    fun parsesOptionalSeqAndTs() {
        val s = Status.parse("""{"state":"game","alive":1,"seq":42,"ts":1712345678}""")
        assertEquals(42L, s.seq)
        assertEquals(1712345678L, s.ts)
    }

    @Test
    fun fallsBackToStseqAndUpdatedAt() {
        val s = Status.parse("""{"state":"game","stseq":"7","updated_at":1712345679}""")
        assertEquals(7L, s.seq)
        assertEquals(1712345679L, s.ts)
    }

    @Test
    fun missingOptionalFieldsUseZero() {
        val s = Status.parse("""{"state":"game"}""")
        assertEquals(0L, s.seq)
        assertEquals(0L, s.ts)
        assertEquals("bin", s.engine)
    }

    @Test
    fun nonPositiveSeqIsIgnored() {
        val s = Status.parse("""{"state":"game","seq":0,"ts":-1}""")
        assertEquals(0L, s.seq)
        assertEquals(0L, s.ts)
    }
}
