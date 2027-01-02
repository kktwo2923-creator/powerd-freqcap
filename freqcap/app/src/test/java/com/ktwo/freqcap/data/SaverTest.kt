package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class SaverTest {
    private val raw =
        """{"ok":true,"state":1,"game_off":1,"game":0,"effective":1,"saver":1,"timeout":1800000,"overlay":1,"watcher":1}"""

    @Test
    fun readsConfigurationAndActualStatusSeparately() {
        val status = parseSaverStatus(raw)
        assertTrue(status.state)
        assertTrue(status.gameOff)
        assertTrue(status.effective)
        assertEquals(1_800_000L, status.timeoutMs)
        assertTrue(status.message().contains("30 分钟"))
    }

    @Test
    fun gamePausePrecedesSystemSaverOff() {
        val status = parseSaverStatus(raw).copy(
            game = true, effective = false, saver = false, overlay = false,
        )
        assertTrue(status.state)
        assertTrue(status.gameOff)
        assertTrue(status.message().contains("游戏中已暂停"))
        assertFalse(status.message().contains("系统省电未开启"))
        assertFalse(status.copy(gameOff = false).message().contains("游戏中已暂停"))
    }

    @Test
    fun distinguishesIdleAndUnavailable() {
        val status = parseSaverStatus(raw)
        assertTrue(status.copy(saver = false, effective = false).message().contains("系统省电未开启"))
        assertTrue(status.copy(watcher = false).message().contains("服务未运行"))
        assertTrue(status.copy(state = false, watcher = false).message().contains("已关闭"))
        assertTrue(status.copy(overlay = false).message().contains("未生效"))
    }

    @Test
    fun onlyMasterSwitchCanBeWritten() {
        val status = parseSaverStatus(raw).copy(state = false, gameOff = true)
        assertFalse(SaverSetting.Main.value(status))
        assertEquals(listOf(SaverSetting.Main), SaverSetting.values().toList())
        assertEquals(listOf("on"), SaverSetting.Main.args(true))
        assertEquals(listOf("off"), SaverSetting.Main.args(false))
        val original = parseSaverStatus(raw.replace("1800000", "45000"))
        assertTrue(original.message().contains("45 秒"))
    }

    @Test
    fun onlyShowToneWhenConfirmedByTheSharedBackend() {
        fun status(bit: Int, color: String) = parseSaverStatus(raw.dropLast(1) +
            """, "protocol":2, "pill_color":"0xe6000000", "charging":$bit, "target_color":"$color"}""")
        val green = status(1, "0xff00bd13")
        assertEquals("电池图标：充电绿 · 30 分钟后息屏", green.message())
        assertTrue(status(0, "0xccffffff").message().contains("浅色"))
        assertTrue(status(0, "0xe6000000").message().contains("深色"))
        assertFalse(green.copy(overlay = false).message().contains("充电绿"))
        assertFalse(green.copy(saver = false).message().contains("充电绿"))
        assertFalse(green.copy(game = true, effective = false).message().contains("充电绿"))
    }

    @Test
    fun unknownAndLegacyColorsFallBackWithoutGuessing() {
        val old = parseSaverStatus(raw)
        assertTrue(old.message().startsWith("省电图标已调整"))
        assertEquals(old.message(), old.copy(charging = false, targetColor = "0xff00bd13").message())
        assertEquals(old.message(), old.copy(charging = true, targetColor = "0xccffffff").message())
        assertEquals(old.message(), old.copy(charging = false, targetColor = "invalid").message())
        assertThrows(Exception::class.java) { parseSaverStatus(raw.dropLast(1) + """, "charging":2}""") }
    }

    @Test
    fun rejectsMissingMalformedOrNegativeAcknowledgement() {
        val invalid = listOf(
            "", "OK", "{}", "[]", raw + " garbage",
            raw.replace("\"ok\":true", "\"ok\":false"),
            raw.replace("\"ok\":true", "\"ok\":\"true\""),
            raw.replace("\"state\":1", "\"state\":2"),
            raw.replace("\"state\":1", "\"state\":\"1\""),
            raw.replace("\"game_off\":1,", ""),
            raw.replace("\"watcher\":1", "\"watcher\":null"),
        )
        for (value in invalid) {
            assertThrows(Exception::class.java) { parseSaverStatus(value) }
        }
    }

    @Test
    fun acceptsOnlyExactReceiptsAndMatchingLegacyValues() {
        val v2 = raw.replaceFirst("{", "{\"protocol\":2,")
        assertTrue(parseSaverStatus(v2).state)
        for (on in listOf(true, false)) {
            val value = if (on) 1 else 0
            checkSaverReply("state=$value\n", SaverSetting.Main, on)
            checkSaverReply("OK", SaverSetting.Main, on)
            checkSaverReply("OK\n", SaverSetting.Main, on)
            assertThrows(Exception::class.java) { checkSaverReply("state=$value", SaverSetting.Main, !on) }
            assertThrows(Exception::class.java) { checkSaverReply("game_off=$value", SaverSetting.Main, on) }
        }
        for (reply in listOf("", "OK extra", "state=0", "state=1\nOK", "{\"ok\":false}")) {
            assertThrows(Exception::class.java) { checkSaverReply(reply, SaverSetting.Main, true) }
        }
    }
}
