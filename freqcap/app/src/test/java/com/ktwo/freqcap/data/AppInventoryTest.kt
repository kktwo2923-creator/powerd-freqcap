package com.ktwo.freqcap.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class AppInventoryTest {
    @Test
    fun `TSV keeps inventory order and prefers an available label for duplicates`() {
        assertEquals(
            listOf(AppEntry("android", "系统"), AppEntry("org.example.app", "org.example.app")),
            parseAppInventory("android\tandroid\r\norg.example.app\t\nandroid\t系统\nandroid\tandroid\n"),
        )
    }

    @Test
    fun `empty stdout, error stdout and malformed rows never become successful refreshes`() {
        for (raw in listOf(" \n", "ERR: no inventory\n", "android\t系统\ninvalid-pkg\tApp\n")) {
            assertThrows(IllegalArgumentException::class.java) { parseAppInventory(raw) }
        }
    }

    @Test
    fun `empty search and broad matches include the entire inventory`() {
        val apps = List(540) { AppEntry("org.example.app$it", "示例应用$it") }
        assertEquals(apps, searchAppInventory(apps, "   "))
        assertEquals(apps, searchAppInventory(apps, "示例"))
        assertEquals(apps, searchAppInventory(apps, "ORG.EXAMPLE"))
        assertEquals(apps.last(), searchAppInventory(apps, apps.last().pkg).first())
        assertEquals(apps.drop(1), searchAppInventory(apps, "", setOf(apps.first().pkg)))
    }

    @Test
    fun `exact package search beats earlier partial and label matches`() {
        val exact = AppEntry("org.example.app", "应用")
        val partial = AppEntry("org.example.application", "其它应用")
        val label = AppEntry("org.other.app", "ORG.EXAMPLE.APP")
        assertEquals(listOf(exact, partial, label), searchAppInventory(listOf(partial, label, exact), " ORG.example.App "))
    }

    @Test
    fun `applied filter preserves installed inventory order and never adds obsolete overrides`() {
        val clone = AppEntry("org.example.clone", "分身应用")
        val regular = AppEntry("org.example.app", "示例应用")
        val other = AppEntry("org.example.other", "其他应用")
        val inventory = listOf(clone, other, regular)
        val applied = setOf("org.example.removed", regular.pkg, clone.pkg)
        assertEquals(listOf(clone, regular), installedAppsWithPolicies(inventory, applied))
        assertEquals(emptyList<AppEntry>(), installedAppsWithPolicies(emptyList(), applied))
        assertEquals(listOf(clone), installedAppsWithPolicies(inventory, applied - regular.pkg))
        assertEquals(listOf(regular), searchAppInventory(installedAppsWithPolicies(inventory, applied), "示例"))
    }

    @Test
    fun `complete package search never synthesizes configured or unknown applications`() {
        val app = AppEntry("org.example.app", "示例应用")
        val inventory = listOf(app)
        val applied = installedAppsWithPolicies(inventory, setOf(app.pkg, "org.example.removed"))
        for (pool in listOf(inventory, applied)) {
            assertEquals(listOf(app), searchAppInventory(pool, " ORG.example.App "))
            assertEquals(emptyList<AppEntry>(), searchAppInventory(pool, "org.example.removed"))
            assertEquals(emptyList<AppEntry>(), searchAppInventory(pool, "org.example.unknown"))
        }
    }
}
