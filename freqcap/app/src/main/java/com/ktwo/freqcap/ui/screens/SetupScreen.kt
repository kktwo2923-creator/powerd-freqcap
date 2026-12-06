package com.ktwo.freqcap.ui.screens

import android.content.Context
import android.content.Intent
import android.provider.Settings
import android.view.accessibility.AccessibilityManager
import android.accessibilityservice.AccessibilityServiceInfo
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.service.ForegroundPublisherService
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.HintText
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.PrimaryBtn
import com.ktwo.freqcap.ui.SecondaryBtn
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SetupRoot
import com.ktwo.freqcap.ui.SetupViewModel
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.MiuixTheme

internal fun isForegroundServiceEnabled(context: Context): Boolean = runCatching {
    val manager = context.getSystemService(AccessibilityManager::class.java) ?: return@runCatching false
    val service = ForegroundPublisherService::class.java.name
    manager.getEnabledAccessibilityServiceList(AccessibilityServiceInfo.FEEDBACK_ALL_MASK).any {
        val info = it.resolveInfo.serviceInfo
        info.packageName == context.packageName && info.name == service
    }
}.getOrDefault(false)

@Composable
internal fun SetupScreen(vm: SetupViewModel) {
    val state by vm.state.collectAsStateWithLifecycle()
    val context = LocalContext.current
    val owner = LocalLifecycleOwner.current
    var a11y by remember(context) { mutableStateOf(isForegroundServiceEnabled(context)) }
    var settingsError by remember { mutableStateOf(false) }
    DisposableEffect(owner, context) {
        val listener = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_RESUME) a11y = isForegroundServiceEnabled(context)
        }
        owner.lifecycle.addObserver(listener)
        onDispose { owner.lifecycle.removeObserver(listener) }
    }
    val granted = state.root == SetupRoot.Granted
    Box(Modifier.fillMaxSize().background(MiuixTheme.colorScheme.background).safeDrawingPadding(),
        contentAlignment = Alignment.TopCenter) {
        Column(
            Modifier.widthIn(max = 520.dp).fillMaxWidth().verticalScroll(rememberScrollState()).padding(20.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            ColGap(16)
            Text("初始化 FreqCap", fontSize = 28.sp, fontWeight = FontWeight.Bold,
                color = MiuixTheme.colorScheme.onSurface)
            CardDesc("完成一次后，之后打开应用不再显示此页。")
            SettingCard(title = "Root 权限", icon = Icons.Info) {
                CardDesc(if (granted) "已授权" else "用于读取模块状态、配置限频和获取已安装应用。请在 Root 管理器中允许并保存授权。")
                if (!granted) {
                    ColGap(10)
                    PrimaryBtn(
                        when (state.root) {
                            SetupRoot.Requesting -> "等待 Root 授权…"
                            SetupRoot.Denied -> "重试授权"
                            else -> "请求 Root 权限"
                        }, Modifier.fillMaxWidth(), enabled = state.root != SetupRoot.Requesting,
                        onClick = vm::requestRoot,
                    )
                }
            }
            SettingCard(title = "无障碍前台检测 · 可选", icon = Icons.Info) {
                CardDesc(if (a11y) "已启用 FreqCap 前台检测" else "用于更及时识别切换到的应用。不开启也能列出应用，前台检测会使用系统 top-app。")
                ColGap(8)
                SecondaryBtn("打开无障碍设置", Modifier.fillMaxWidth(), enabled = granted && !state.saving) {
                    settingsError = runCatching {
                        context.startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS))
                    }.isFailure
                }
                if (settingsError) HintText("无法打开设置，可在系统的无障碍服务列表中手动查找 FreqCap。")
            }
            state.error?.let { HintText(it) }
            PrimaryBtn(
                when {
                    state.saving -> "正在保存…"
                    !granted -> "授权 Root 后继续"
                    a11y -> "完成初始化"
                    else -> "跳过无障碍并完成"
                }, Modifier.fillMaxWidth(), enabled = granted && !state.saving, onClick = vm::complete,
            )
            ColGap(12)
        }
    }
}
