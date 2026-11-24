package com.ktwo.freqcap.ui

import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.addPathNodes
import androidx.compose.ui.unit.dp
import top.yukonga.miuix.kmp.icon.MiuixIcons
import top.yukonga.miuix.kmp.icon.basic.Check
import top.yukonga.miuix.kmp.icon.basic.Search
import top.yukonga.miuix.kmp.icon.extended.Add
import top.yukonga.miuix.kmp.icon.extended.Backup
import top.yukonga.miuix.kmp.icon.extended.Delete
import top.yukonga.miuix.kmp.icon.extended.Info
import top.yukonga.miuix.kmp.icon.extended.Refresh
import top.yukonga.miuix.kmp.icon.extended.Remove
import top.yukonga.miuix.kmp.icon.extended.Tune
import top.yukonga.miuix.kmp.icon.extended.Settings

/** 图标集合：优先用 Miuix 自带图标，缺的用 Material 路径自绘。 */
object Icons {

    val Refresh: ImageVector get() = MiuixIcons.Refresh
    val Delete: ImageVector get() = MiuixIcons.Delete
    val Add: ImageVector get() = MiuixIcons.Add
    val Search: ImageVector get() = MiuixIcons.Basic.Search
    val Clear: ImageVector get() = MiuixIcons.Remove
    val Backup: ImageVector get() = MiuixIcons.Backup
    val Info: ImageVector get() = MiuixIcons.Info
    val Check: ImageVector get() = MiuixIcons.Basic.Check
    val Tune: ImageVector get() = MiuixIcons.Tune
    val Settings: ImageVector get() = MiuixIcons.Settings

    private fun custom(name: String, pathData: String): ImageVector =
        ImageVector.Builder(
            name = name,
            defaultWidth = 24.dp,
            defaultHeight = 24.dp,
            viewportWidth = 24f,
            viewportHeight = 24f,
        ).addPath(
            pathData = addPathNodes(pathData),
            fill = SolidColor(Color.White),
        ).build()

    val Home: ImageVector by lazy { custom("Home", "M10 20v-6h4v6h5v-8h3L12 3 2 12h3v8z") }

    val Apps: ImageVector by lazy {
        custom(
            "Apps",
            "M4 8h4V4H4v4zm6 12h4v-4h-4v4zM4 20h4v-4H4v4zm0-6h4v-4H4v4zm6 0h4v-4h-4v4zm6-10v4h4V4h-4zm-6 4h4V4h-4v4zm6 6h4v-4h-4v4zm0 6h4v-4h-4v4z",
        )
    }

    val Bolt: ImageVector by lazy { custom("Bolt", "M7 2v11h3v9l7-12h-4l4-8z") }

    val Chip: ImageVector by lazy {
        custom(
            "Chip",
            "M9 3v2H7v2H5v2h2v2H5v2h2v2H5v2h2v2h2v2h2v-2h2v2h2v-2h2v2h2v-2h2v-2h2v-2h-2v-2h2v-2h-2V9h2V7h-2V5h-2V3h-2v2h-2V3h-2v2h-2V3H9zm0 4h6v10H9V7z",
        )
    }

    val Terminal: ImageVector by lazy {
        custom("Terminal", "M4 4h16v16H4V4zm2 4l3 3-3 3v0l1.4 1.4L12 11 7.4 6.6 6 8zm6 7h6v-2h-6v2z")
    }
}
