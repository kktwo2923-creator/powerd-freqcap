package com.kyant.backdrop.catalog.utils

import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.luminance
import top.yukonga.miuix.kmp.theme.MiuixTheme

/**
 * Catalog 组件的明暗判定统一走这里：
 * 跟随应用当前主题（AppSettings.darkMode 可手动覆盖），而不是系统深色开关。
 * MiuiX 的 colorScheme 是 Composable 读取，重组即时生效。
 */
@Composable
fun catalogIsDark(): Boolean = MiuixTheme.colorScheme.background.luminance() <= 0.5f
