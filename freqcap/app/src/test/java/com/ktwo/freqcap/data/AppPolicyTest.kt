package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Test

class AppPolicyTest {
    @Test
    fun labelsAndKeysMatchThePolicyContract() {
        assertEquals(
            listOf(
                "default" to "普通应用",
                "blacklist" to "黑名单 · 系统接管",
                "game" to "游戏",
                "media" to "视频",
                "music" to "音乐",
                "social" to "社交",
                "reading" to "阅读",
                "navigation" to "导航",
                "camera" to "相机",
            ),
            AppPolicy.entries.map { it.key to it.label },
        )
    }

    @Test
    fun readsEffectivePoliciesWithoutAnInventory() {
        val snapshot = parseAppPolicies(
            """
            {
              "policies": {
                "com.example.game": "game",
                "com.example.video": "media",
                "com.example.audio": "music",
                "com.example.chat": "social",
                "com.example.books": "reading",
                "com.example.map": "navigation",
                "com.example.old_camera": "camera"
              }
            }
            """.trimIndent(),
        )

        assertEquals(
            mapOf(
                "com.example.game" to AppPolicy.Game,
                "com.example.video" to AppPolicy.Media,
                "com.example.audio" to AppPolicy.Music,
                "com.example.chat" to AppPolicy.Social,
                "com.example.books" to AppPolicy.Reading,
                "com.example.map" to AppPolicy.Navigation,
                "com.example.old_camera" to AppPolicy.Camera,
            ),
            snapshot,
        )
        assertEquals(AppPolicy.Default, snapshot.policyFor("com.example.absent"))
    }

    @Test
    fun emptyPoliciesIsValidAndExplicitDefaultDoesNotCountAsConfigured() {
        assertEquals(emptyMap<String, AppPolicy>(), parseAppPolicies("""{"policies":{}}"""))
        val snapshot = parseAppPolicies(
            """{"policies":{"android":"default","com.example.video":"media"}}""",
        )
        assertFalse("android" in snapshot)
        assertEquals(AppPolicy.Default, snapshot.policyFor("android"))
        assertEquals(AppPolicy.Media, snapshot.policyFor("com.example.video"))
    }

    @Test
    fun readsBlacklistOnlyFromConfirmedModuleCapability() {
        val fresh = parseAppPolicySnapshot("""{"supports_blacklist":true,"policies":{"com.example.bypass":"blacklist"}}""")
        assertEquals(true, fresh.supportsBlacklist)
        assertEquals(AppPolicy.Blacklist, fresh.policies.policyFor("com.example.bypass"))
        assertFalse(parseAppPolicySnapshot("""{"policies":{}}""").supportsBlacklist)
        assertFalse(parseAppPolicySnapshot("""{"supports_blacklist":"true","policies":{}}""").supportsBlacklist)
    }

    @Test
    fun rejectsInvalidResponseRatherThanInterpretingItAsDefault() {
        val invalidResponses = listOf(
            "",
            "OK",
            "{}",
            "[]",
            """{"policies":null}""",
            """{"policies":[]}""",
            """{"policies":{"com.example.app":"future_policy"}}""",
            """{"policies":{"com.example.app":"Game"}}""",
            """{"policies":{"com.example.app":42}}""",
            """{"policies":{"com.example.app":null}}""",
            """{"policies":{"com..example":"game"}}""",
            """{"policies":{"com.example.media":"media","bad package":"game"}}""",
            """{"policies":{}} trailing""",
            """{"policies":{""",
        )
        for (raw in invalidResponses) {
            assertThrows("Unexpected acceptance of $raw", Exception::class.java) {
                parseAppPolicies(raw)
            }
        }
    }
}
