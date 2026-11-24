package com.ktwo.freqcap.ui.screens

import android.content.Intent
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.ui.AppSettings
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.BackgroundImage
import com.ktwo.freqcap.ui.GlassActionRow
import com.ktwo.freqcap.ui.GlassDialog
import com.ktwo.freqcap.ui.GlassDialogHint
import com.ktwo.freqcap.ui.GlassOptionRow
import com.ktwo.freqcap.ui.ScreenColumn
import com.kyant.backdrop.drawBackdrop
import com.kyant.backdrop.effects.lens
import com.kyant.backdrop.effects.vibrancy
import kotlinx.coroutines.launch
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.preference.ArrowPreference
import top.yukonga.miuix.kmp.preference.SwitchPreference
import top.yukonga.miuix.kmp.theme.MiuixTheme

/** 设置页：1:1 还原 SukiSU-Ultra 的结构 —— 卡片内逐行 Switch/ArrowPreference。 */
@Composable
fun SettingsScreen(vm: AppVm) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val dark = MiuixTheme.colorScheme.background.luminance() <= 0.5f

    var themeDialog by remember { mutableStateOf(false) }
    var accentDialog by remember { mutableStateOf(false) }
    var glassDialog by remember { mutableStateOf(false) }
    var modeDialog by remember { mutableStateOf(false) }
    var engineDialog by remember { mutableStateOf(false) }
    var bgDialog by remember { mutableStateOf(false) }
    var showAbout by remember { mutableStateOf(false) }

    val themeText = when (AppSettings.darkMode) {
        1 -> "浅色模式"; 2 -> "深色模式"; else -> "跟随系统"
    }
    val accentText = AppSettings.accents
        .getOrElse(AppSettings.accentIndex) { AppSettings.accents.first() }.first
    val glassText = if (AppSettings.glassOn) "开启" else "关闭"
    // 模式以模块配置为准（AppSettings.limitMode 只做缓存，进页面时同步）
    val confMode = vm.confOf("LIMIT_MODE")
    val isAdvanced = confMode != "basic"
    val modeText = if (isAdvanced) "进阶限频" else "基础限频"

    // 相册选图（系统图片选择器，只读权限即可）
    val pickImage = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.GetContent()
    ) { uri: Uri? ->
        if (uri != null) scope.launch { BackgroundImage.setFromUri(context, uri) }
    }

    ScreenColumn(vm) {
        // ── 外观 ───────────────────────────────────────────────────────
        SectionCard {
            ArrowPreference(
                title = "界面模式",
                summary = "$themeText · 控制本应用明暗，不影响系统深色模式",
                onClick = { themeDialog = true },
            )
            ArrowPreference(
                title = "主题色",
                summary = "● $accentText",
                onClick = { accentDialog = true },
            )
            ArrowPreference(
                title = "液态玻璃",
                summary = "$glassText · Kyant Backdrop 折射材质",
                onClick = { glassDialog = true },
            )
            ArrowPreference(
                title = "自定义背景图",
                summary = if (BackgroundImage.bitmap != null)
                    "已设置 · 玻璃将折射图片内容"
                else
                    "未设置 · 使用纯色背景",
                onClick = { bgDialog = true },
            )
        }

        // ── 限频 ───────────────────────────────────────────────────────
        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            ArrowPreference(
                title = "限频模式",
                summary = "$modeText · 基础只封顶+游戏接管；进阶开放场景化与辅助调速器",
                onClick = { modeDialog = true },
            )
            val eng by vm.engine.collectAsStateWithLifecycle()
            val engBusy by vm.engineBusy.collectAsStateWithLifecycle()
            ArrowPreference(
                title = "运行引擎",
                summary = when {
                    engBusy -> "切换中…"
                    !eng.alive -> "${vm.engineLabel(eng.engine)} · 未运行"
                    eng.running.isNotEmpty() && eng.running != eng.engine ->
                        "${vm.engineLabel(eng.engine)} · 正在重启…"
                    else -> "${vm.engineLabel(eng.engine)} · 运行中"
                },
                onClick = { if (!engBusy) engineDialog = true },
            )
        }

        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            ArrowPreference(
                title = "关于",
                summary = "模块信息 · 更新日志 · 联系方式",
                onClick = { showAbout = true },
            )
        }

        // ── 检测 ───────────────────────────────────────────────────────
        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            com.ktwo.freqcap.ui.GlassSwitchRow(
                title = "自动刷新状态",
                summary = "首页状态与日志定时刷新（状态 2 秒，日志 5 秒）",
                checked = AppSettings.swAutoRefresh,
                onCheckedChange = {
                    AppSettings.setSwitch(context, "auto_refresh", it)
                    vm.setAutoRefresh(it)
                },
            )
            com.ktwo.freqcap.ui.GlassSwitchRow(
                title = "前台应用检测",
                summary = "与模块互斥：App 检测时模块复用结果，不重复 dumpsys",
                checked = AppSettings.swForegroundDetect,
                onCheckedChange = {
                    AppSettings.setSwitch(context, "fg_detect", it)
                    vm.setDetectOn(it)
                },
            )
        }

        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            Text(
                text = "设置保存在本应用，不写入模块 powerd.conf；限频模式除外（会写入并重启守护）。",
                fontSize = 12.sp,
                lineHeight = 18.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                modifier = Modifier.padding(horizontal = 4.dp, vertical = 8.dp),
            )
        }
    }

    // ── 弹窗 ───────────────────────────────────────────────────────────
    if (showAbout) {
        AboutSubPage(onBack = { showAbout = false }, vm = vm)
    }

    if (themeDialog) {
        GlassDialog(title = "界面模式", onDismiss = { themeDialog = false }) {
            listOf("跟随系统", "浅色模式", "深色模式").forEachIndexed { i, opt ->
                GlassOptionRow(opt, selected = i == AppSettings.darkMode, onClick = {
                    AppSettings.setDarkMode(context, i)
                    themeDialog = false
})
            }
        }
    }

    if (accentDialog) {
        GlassDialog(title = "主题色", onDismiss = { accentDialog = false }) {
            AppSettings.accents.forEachIndexed { i, accent ->
                GlassOptionRow(accent.first, selected = i == AppSettings.accentIndex, onClick = {
                    AppSettings.setAccent(context, i)
                    accentDialog = false
})
            }
        }
    }

    if (glassDialog) {
        GlassDialog(title = "液态玻璃", onDismiss = { glassDialog = false }) {
            GlassOptionRow("关闭", selected = !AppSettings.glassOn, onClick = {
                AppSettings.setGlass(context, false)
                glassDialog = false
})
            GlassOptionRow("开启", selected = AppSettings.glassOn, onClick = {
                AppSettings.setGlass(context, true)
                glassDialog = false
})
            GlassDialogHint("开启后卡片、滑块、开关与弹窗使用 Kyant Backdrop 折射材质，GPU 占用略高。")
        }
    }

    if (modeDialog) {
        GlassDialog(title = "限频模式", onDismiss = { modeDialog = false }) {
            GlassOptionRow("基础限频", selected = !isAdvanced, onClick = {
                AppSettings.setLimitMode(context, 0)
                modeDialog = false
                vm.applyLimitMode(0)
})
            GlassOptionRow("进阶限频", selected = isAdvanced, onClick = {
                AppSettings.setLimitMode(context, 1)
                modeDialog = false
                vm.applyLimitMode(1)
})
            GlassDialogHint("基础只封顶 + 游戏接管；进阶开放场景化与辅助调速器。")
        }
    }

    if (engineDialog) {
        val eng by vm.engine.collectAsStateWithLifecycle()
        GlassDialog(title = "运行引擎", onDismiss = { engineDialog = false }) {
            GlassOptionRow(
                "二进制（默认）", selected = eng.engine == "bin",
                onClick = {
                    engineDialog = false
                    vm.setEngine("bin")
                },
            )
            GlassOptionRow(
                "脚本（兼容）", selected = eng.engine == "sh",
                onClick = {
                    engineDialog = false
                    vm.setEngine("sh")
                },
            )
            GlassDialogHint(
                "两个引擎功能一致：场景名单、深度睡眠、调速器参数、SoC 基线都由 " +
                "profiles/<SoC>.toml 驱动，限频效果相同。" +
                "区别在实现：二进制是 C++ 常驻进程，占用略高但响应快、参数更全；" +
                "脚本靠 sh 巡检，省内存、对老设备兼容更好。" +
                "切换会停止并重启守护，期间约 5~15 秒不施加限频。"
            )
        }
    }

    // 背景图：选择 / 恢复默认
    if (bgDialog) {
        GlassDialog(title = "自定义背景图", onDismiss = { bgDialog = false }) {
            GlassDialogHint("背景会被液态玻璃折射；选择相册中的图片作为应用背景。")
            Column(modifier = Modifier.padding(top = 10.dp)) {
                GlassActionRow("从相册选择…", onClick = {
                    bgDialog = false
                    runCatching { pickImage.launch("image/*") }
                        .onFailure { vm.toast("无法打开系统图片选择器") }
})
                if (BackgroundImage.bitmap != null) {
                    GlassActionRow("恢复默认背景", danger = true, onClick = {
                        scope.launch {
                            BackgroundImage.clear(context)
                            bgDialog = false
                        }
})
                }
            }
        }
    }
}

@Composable
private fun SectionCard(
    modifier: Modifier = Modifier,
    content: @Composable () -> Unit,
) {
    val backdrop = com.ktwo.freqcap.ui.LocalLayerBackdrop.current
    val glassOn = com.ktwo.freqcap.ui.AppSettings.glassOn && backdrop != null

    if (glassOn && backdrop != null) {
        // Catalog ScrollContainerContent 同款玻璃卡片
        Box(
            modifier = modifier
                .fillMaxWidth()
                .drawBackdrop(
                    backdrop = backdrop,
                    shape = { com.kyant.shapes.RoundedRectangle(com.ktwo.freqcap.ui.Tok.CardRadius) },
                    effects = {
                        vibrancy()
                        lens(16f.dp.toPx(), 32f.dp.toPx())
                    },
                    onDrawSurface = {
                        drawRect(Color(0xFFFAFAFA).copy(alpha = 0.08f))
                    },
                )
        ) {
            Column(modifier = Modifier.fillMaxWidth().padding(16.dp, 8.dp)) {
                content()
            }
        }
    } else {
        Box(
            modifier = modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(20.dp))
                .background(MiuixTheme.colorScheme.surfaceContainer.copy(alpha = 0.94f))
                .border(
                    1.dp,
                    MiuixTheme.colorScheme.outline.copy(alpha = 0.35f),
                    RoundedCornerShape(20.dp),
                )
                .padding(horizontal = 16.dp, vertical = 8.dp),
        ) {
            Column(modifier = Modifier.fillMaxWidth()) {
                content()
            }
        }
    }
}
