package com.ktwo.freqcap.data

import org.junit.Assert.assertTrue
import org.junit.Test

class ForegroundAssistStatusTest {
    @Test fun savedAuthorizationDoesNotMeanAndroidHasBoundTheService() {
        assertTrue(ForegroundAssistLink(true, false).message(null).contains("等待 Android 连接"))
        assertTrue(ForegroundAssistLink(true, null).message(null).contains("连接状态暂不可读"))
        assertTrue(ForegroundAssistLink(null, false).message(null).contains("无法确认授权"))
    }

    @Test fun compatibilityFileNeverClaimsAnAccessibilityHit() {
        val present = ForegroundAssistLink(true, true)
        val legacy = Status.parse("""{"fg_src":"freqcap_legacy","fg":"com.test.chat","screen":"on"}""")
        assertTrue(present.message(legacy).contains("旧版兼容提示"))
        val missing = Status.parse("""{"fg_src":"","fg":"","screen":"on"}""")
        assertTrue(present.message(missing).contains("暂未识别前台"))
    }

    @Test fun currentStateDescribesTheActualSourceNotTheAuthorization() {
        val cpuset = Status.parse("""{"fg_src":"top_app_cpuset","screen":"on"}""")
        val a11y = Status.parse("""{"fg_src":"freqcap_accessibility","screen":"on"}""")
        val asleep = Status.parse("""{"fg_src":"freqcap_accessibility","screen":"off"}""")
        val present = ForegroundAssistLink(true, true)
        assertTrue(present.message(cpuset).contains("核心正在用 top-app"))
        assertTrue(present.message(a11y).contains("核心正在使用无障碍"))
        assertTrue(present.message(asleep).contains("息屏暂停"))
        assertTrue(ForegroundAssistLink(false, true).message(a11y).startsWith("未授权"))
    }
}
