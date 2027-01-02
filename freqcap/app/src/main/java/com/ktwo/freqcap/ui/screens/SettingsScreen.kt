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
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LifecycleEventEffect
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.data.LimitMode
import com.ktwo.freqcap.data.SaverSetting
import com.ktwo.freqcap.ui.SmallButton
import com.ktwo.freqcap.ui.AppSettings
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.BackgroundImage
import com.ktwo.freqcap.ui.GlassActionRow
import com.ktwo.freqcap.ui.GlassDialog
import com.ktwo.freqcap.ui.GlassDialogHint
import com.ktwo.freqcap.ui.GlassOptionRow
import com.ktwo.freqcap.ui.ScreenColumn
import com.ktwo.freqcap.util.Fmt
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
internal fun SettingsScreen(vm: AppVm, recentTaskBusy: Boolean, onHideRecentTaskCardChange: (Boolean) -> Unit) {
    val context = LocalContext.current
    val foregroundAssist by com.ktwo.freqcap.ui.foregroundAssistLink()
    val telemetry by vm.telemetry.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    val dark = MiuixTheme.colorScheme.background.luminance() <= 0.5f

    var themeDialog by remember { mutableStateOf(false) }
    var accentDialog by remember { mutableStateOf(false) }
    var glassDialog by remember { mutableStateOf(false) }
    var modeDialog by remember { mutableStateOf(false) }
    var bgDialog by remember { mutableStateOf(false) }
    var showAbout by remember { mutableStateOf(false) }

    val themeText = when (AppSettings.darkMode) {
        1 -> "浅色模式"; 2 -> "深色模式"; else -> "跟随系统"
    }
    val accentText = AppSettings.accents
        .getOrElse(AppSettings.accentIndex) { AppSettings.accents.first() }.first
    val glassText = if (AppSettings.glassOn) "开启" else "关闭"
    val orig by vm.orig.collectAsStateWithLifecycle()
    val modeTarget by vm.modeTarget.collectAsStateWithLifecycle()
    val saving by vm.saving.collectAsStateWithLifecycle()
    val waltBusy by vm.waltBusy.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val autoRefresh by vm.autoRefresh.collectAsStateWithLifecycle()
    val configuredMode = LimitMode.fromWire(orig["LIMIT_MODE"])
    val modeText = if (modeTarget != null) "正在切换到「${Fmt.modeText(modeTarget)}」…" else Fmt.modeText(configuredMode)
    val installedModule by vm.prop.collectAsStateWithLifecycle()
    val smartAvailable = (installedModule.versionCode.toIntOrNull() ?: 0) >= 1405
    val modeEditable = orig.isNotEmpty() && modeTarget == null && !saving && !waltBusy && !busy
    val saver by vm.saver.collectAsStateWithLifecycle()
    val saverStatus = saver.status
    val saverEditable = saverStatus != null && !saver.busy

    LifecycleEventEffect(Lifecycle.Event.ON_RESUME) { vm.updateSaver() }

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
                summary = "$modeText · 「限频」含应用场景频率策略；「智能」使用 Kin / ABS 自适应",
                onClick = { if (modeEditable) modeDialog = true },
            )
        }

        // ── 常态省电 ───────────────────────────────────────────────────
        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            SwitchPreference(
                title = "常态省电",
                summary = "让手机更省电",
                checked = saverStatus?.state == true,
                enabled = saverEditable,
                onCheckedChange = { vm.updateSaver(SaverSetting.Main, it) },
            )
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    text = if (saver.busy) "正在核对省电状态…" else saver.error ?: saverStatus?.message() ?: "正在读取…",
                    modifier = Modifier.weight(1f).padding(4.dp),
                    fontSize = 12.sp,
                    lineHeight = 18.sp,
                    color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                )
                SmallButton(text = if (saver.error == null) "刷新" else "重试", enabled = !saver.busy) {
                    vm.updateSaver()
                }
            }
        }

        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            ArrowPreference(
                title = "关于",
                summary = "在线更新 · 模块信息 · 更新日志",
                onClick = { showAbout = true },
            )
        }

        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            SwitchPreference(
                title = "关闭广告",
                summary = "开启后不再显示「动态智能限频」的开屏广告。",
                checked = AppSettings.splashAdsDisabled,
                onCheckedChange = { AppSettings.setSplashAdsDisabled(context, it) },
            )
            SwitchPreference(
                title = "隐藏后台卡片",
                summary = "隐藏最近任务里的「动态智能限频」卡片。仍可从桌面打开；不影响限频守护。",
                checked = AppSettings.hideRecentTaskCard,
                enabled = !recentTaskBusy,
                onCheckedChange = onHideRecentTaskCardChange,
            )
        }

        // ── 检测 ───────────────────────────────────────────────────────
        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            ArrowPreference(
                title = "前台检测辅助",
                summary = foregroundAssist.message(telemetry.liveStatus),
                onClick = {
                    runCatching {
                        context.startActivity(Intent(android.provider.Settings.ACTION_ACCESSIBILITY_SETTINGS))
                    }.onFailure { vm.toast("无法打开系统无障碍设置") }
                },
            )
            com.ktwo.freqcap.ui.GlassSwitchRow(
                title = "自动刷新日志",
                summary = "只控制首页日志刷新，运行状态与前台仍自动更新",
                checked = autoRefresh,
                onCheckedChange = vm::setAutoRefresh,
            )
        }

        SectionCard(modifier = Modifier.padding(top = 12.dp)) {
            Text(
                text = "外观与日志刷新偏好仅保存在 App；限频模式写入模块配置。",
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
            LimitMode.entries.filter { it != LimitMode.Advanced || smartAvailable }.forEach { mode ->
                GlassOptionRow(Fmt.modeText(mode), selected = configuredMode == mode, onClick = {
                    modeDialog = false
                    vm.applyLimitMode(mode)
                })
            }
            GlassDialogHint("「限频」可按场景单独选择 CPU 和 GPU 频率上限。最高档表示不额外限频，不会强制满频。" +
                (if (smartAvailable) "「智能」结合 Kin / ABS 的负载、温度和时段自适应调整上限；「关闭限频」停止守护。"
                else "安装 v1.4.5 模块后可使用真正的「智能」；「关闭限频」停止守护。"))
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
