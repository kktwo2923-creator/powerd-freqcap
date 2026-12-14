package com.ktwo.freqcap

import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.draw.shadow
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInRoot
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.viewmodel.compose.viewModel
import com.ktwo.freqcap.ui.AppSettings
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.RecentTaskCard
import kotlinx.coroutines.launch
import com.kyant.shapes.Capsule
import com.kyant.backdrop.catalog.components.LiquidBottomTab
import com.kyant.backdrop.catalog.components.LiquidBottomTabs
import com.kyant.backdrop.drawBackdrop
import com.kyant.backdrop.effects.blur
import com.kyant.backdrop.effects.lens
import com.kyant.backdrop.effects.vibrancy
import com.kyant.backdrop.backdrops.layerBackdrop
import com.kyant.backdrop.backdrops.rememberLayerBackdrop
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.Phase
import com.ktwo.freqcap.ui.Tok
import com.ktwo.freqcap.ui.screens.AboutScreen
import com.ktwo.freqcap.ui.screens.AppsScreen
import com.ktwo.freqcap.ui.screens.ConfigScreen
import com.ktwo.freqcap.ui.screens.HomeScreen
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.ColorSchemeMode
import top.yukonga.miuix.kmp.theme.MiuixTheme
import top.yukonga.miuix.kmp.theme.ThemeController

class MainActivity : ComponentActivity() {
    private var recentTaskBusy by mutableStateOf(false)
    private var recentTaskApplied = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        AppSettings.load(this)
        setContent {
            val schemeMode = when (com.ktwo.freqcap.ui.AppSettings.darkMode) {
                1 -> ColorSchemeMode.Light
                2 -> ColorSchemeMode.Dark
                else -> ColorSchemeMode.System
            }
            val controller = remember(schemeMode) { ThemeController(schemeMode) }
            MiuixTheme(controller = controller) {
                val setup: com.ktwo.freqcap.ui.SetupViewModel = viewModel()
                val state by setup.state.collectAsStateWithLifecycle()
                ApplyAccent()
                if (state.completed) {
                    val vm: AppVm = viewModel()
                    AppShell(vm, recentTaskBusy, ::changeRecentTaskCard)
                } else {
                    com.ktwo.freqcap.ui.screens.SetupScreen(setup)
                }
            }
        }
    }

    override fun onResume() {
        super.onResume()
        if (!recentTaskApplied) applyRecentTaskCard(AppSettings.hideRecentTaskCard, saveChoice = false)
    }

    private fun changeRecentTaskCard(hidden: Boolean) {
        applyRecentTaskCard(hidden, saveChoice = true)
    }

    private fun applyRecentTaskCard(hidden: Boolean, saveChoice: Boolean) {
        if (recentTaskBusy) return
        recentTaskBusy = true
        lifecycleScope.launch {
            try {
                recentTaskApplied = RecentTaskCard.apply(this@MainActivity, hidden)
                if (saveChoice) {
                    if (recentTaskApplied) {
                        AppSettings.setHideRecentTaskCard(this@MainActivity, hidden)
                    } else {
                        Toast.makeText(this@MainActivity, "未能更新后台卡片，请重试", Toast.LENGTH_SHORT).show()
                    }
                }
            } finally {
                recentTaskBusy = false
            }
        }
    }
}

private data class Tab(val label: String, val icon: ImageVector)

/** 把设置里的主色写进主题：改 controller 持有的 Colors 副本（深浅两套都覆盖）。 */
/** 应用层主色覆盖：主题切换时即时生效，不必改动 MiuiX 内部只读结构。 */
@Composable
fun ApplyAccent() {
    // AppSettings.accentIndex 是可观察状态，读取即订阅重组；
    // 具体使用方通过 AppSettings.accentForTheme() 取当前主色。
}

@Composable
private fun AppShell(vm: AppVm, recentTaskBusy: Boolean, onHideRecentTaskCardChange: (Boolean) -> Unit) {
    val owner = LocalLifecycleOwner.current
    DisposableEffect(owner) {
        val obs = LifecycleEventObserver { _, event ->
            when (event) {
                Lifecycle.Event.ON_START -> {
                    vm.start()
                    vm.startPolling()
                    vm.startLogPolling()
                    vm.syncConfig()
                }
                Lifecycle.Event.ON_STOP -> {
                    vm.stopPolling()
                    vm.stopLogPolling()
                }
                else -> Unit
            }
        }
        owner.lifecycle.addObserver(obs)
        onDispose { owner.lifecycle.removeObserver(obs) }
    }

    // 背景图：启动时若已设置则解码一次（之后走内存缓存）
    val bgCtx = androidx.compose.ui.platform.LocalContext.current
    androidx.compose.runtime.LaunchedEffect(Unit) {
        com.ktwo.freqcap.ui.BackgroundImage.load(bgCtx)
        com.ktwo.freqcap.ui.BackgroundImage.ensureDecoded(bgCtx)
    }

    var tab by remember { mutableIntStateOf(0) }
    var showUpdateHelp by androidx.compose.runtime.saveable.rememberSaveable { androidx.compose.runtime.mutableStateOf(false) }
    val phase by vm.phase.collectAsStateWithLifecycle()
    val telemetry by vm.telemetry.collectAsStateWithLifecycle()
    val toast by vm.toast.collectAsStateWithLifecycle()

    // 双层 LayerBackdrop：卡片采样 bgBackdrop（背景光斑），底栏采样 contentBackdrop（含页面）
    val bgForBackdrop = MiuixTheme.colorScheme.background
    val bgBackdrop = com.kyant.backdrop.backdrops.rememberLayerBackdrop {
        drawRect(bgForBackdrop)
        drawContent()
    }
    val contentBackdrop = com.kyant.backdrop.backdrops.rememberLayerBackdrop {
        drawRect(Color.Transparent)
        drawContent()
    }

    androidx.compose.runtime.CompositionLocalProvider(
        com.ktwo.freqcap.ui.LocalLayerBackdrop provides bgBackdrop
    ) {
        Box(modifier = Modifier.fillMaxSize()) {
            // ── 背景光斑（bgBackdrop 的采样源）────────────────────────────
            Box(modifier = Modifier.fillMaxSize().layerBackdrop(bgBackdrop)) {
                com.ktwo.freqcap.ui.GlassBackground()
            }

            // ── 页面（contentBackdrop 的采样源：底栏玻璃折射页面内容）────
            Box(modifier = Modifier.fillMaxSize().layerBackdrop(contentBackdrop)) {
                when (phase) {
                    Phase.Loading -> FullScreenText(listOf("正在连接设备…"))
                    Phase.NoRoot -> ErrorPage(
                        lines = listOf("无法获取 root 权限", "请在 Root 管理器中授予本应用权限后重试"),
                        diag = "",
                        onRetry = { vm.retry() },
                        onUpdates = { showUpdateHelp = true },
                    )
                    Phase.NoModule -> ErrorPage(
                        lines = listOf("未找到配套 FreqCap 模块", "请安装与此 App 配套的 KTU 模块，重启后再试"),
                        diag = vm.diag.collectAsStateWithLifecycle().value,
                        onRetry = { vm.retry() },
                        onUpdates = { showUpdateHelp = true },
                    )
                    Phase.Ready -> {
                        Box(Modifier.fillMaxSize()) {
                            when (tab) {
                                0 -> HomeScreen(vm)
                                1 -> ConfigScreen(vm)
                                2 -> AppsScreen(vm)
                                else -> com.ktwo.freqcap.ui.screens.SettingsScreen(vm, recentTaskBusy, onHideRecentTaskCardChange)
                            }
                        }
                    }
                }
            }

            // ── 顶层：液态玻璃底栏 + Toast ────────────────────────────────
            if (phase == Phase.Ready) {
                NavBar(
                    tab = tab,
                    onTab = { tab = it },
                    statusOk = telemetry.statusOk,
                    backdrop = contentBackdrop,
                    modifier = Modifier.align(Alignment.BottomCenter),
                )
            }
            // 开屏广告只在进入 App 时判定；重新允许广告不在设置页弹出。
            val splashCtx = androidx.compose.ui.platform.LocalContext.current
            val adsDisabled = AppSettings.splashAdsDisabled
            var splashOn by remember { mutableStateOf(false) }
            LaunchedEffect(Unit) {
                splashOn = com.ktwo.freqcap.ui.SplashPolicy.shouldShow(splashCtx, AppSettings.splashAdsDisabled)
            }
            LaunchedEffect(adsDisabled) {
                if (adsDisabled) splashOn = false
            }
            if (!adsDisabled && splashOn) {
                com.ktwo.freqcap.ui.SplashOverlay { splashOn = false }
            }

            if (showUpdateHelp) {
                com.ktwo.freqcap.ui.screens.AboutSubPage(onBack = { showUpdateHelp = false }, vm = vm)
            }

            if (toast != null) {
                ToastCapsule(
                    text = toast ?: "",
                    modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 120.dp),
                )
            }
        }
    }
}

@Composable
fun ToastCapsule(text: String, modifier: Modifier = Modifier) {
    com.ktwo.freqcap.ui.GlassSurface(
        shape = RoundedCornerShape(30.dp),
        alpha = 0.72f,
        elevation = 14.dp,
        modifier = modifier,
    ) {
        Box(modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp)) {
            Text(text = text, fontSize = 14.sp, color = MiuixTheme.colorScheme.onSurfaceContainer)
        }
    }
}

@Composable
fun FullScreenText(lines: List<String>) {
    Column(
        modifier = Modifier.fillMaxSize().padding(horizontal = 24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        for (l in lines) {
            Text(text = l, fontSize = 14.sp, lineHeight = 28.sp, color = MiuixTheme.colorScheme.onSurfaceContainerVariant)
        }
    }
}

@Composable
fun ErrorPage(lines: List<String>, diag: String, onRetry: (() -> Unit)? = null, onUpdates: (() -> Unit)? = null) {
    Column(
        modifier = Modifier.fillMaxSize().padding(horizontal = Tok.PagePad),
        verticalArrangement = Arrangement.Center,
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(20.dp))
                .background(MiuixTheme.colorScheme.errorContainer)
                .padding(horizontal = 20.dp, vertical = 28.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            for (l in lines) {
                Text(text = l, fontSize = 14.sp, lineHeight = 28.sp, color = MiuixTheme.colorScheme.onErrorContainer)
            }
            if (onRetry != null) {
                Spacer(Modifier.height(16.dp))
                top.yukonga.miuix.kmp.basic.TextButton(
                    text = "重试",
                    onClick = onRetry,
                    cornerRadius = 30.dp,
                    minHeight = 40.dp,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            if (onUpdates != null) {
                Spacer(Modifier.height(8.dp))
                com.ktwo.freqcap.ui.SecondaryBtn("检查应用更新", Modifier.fillMaxWidth(), onClick = onUpdates)
            }
            if (diag.isNotEmpty()) {
                Spacer(Modifier.height(14.dp))
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(12.dp))
                        .background(Color(0x22000000))
                        .padding(12.dp),
                ) {
                    Text(text = diag, fontSize = 12.sp, fontFamily = androidx.compose.ui.text.font.FontFamily.Monospace, color = MiuixTheme.colorScheme.onErrorContainer)
                }
            }
        }
    }
}

@Composable
fun NavBar(
    tab: Int,
    onTab: (Int) -> Unit,
    statusOk: Boolean,
    backdrop: com.kyant.backdrop.backdrops.LayerBackdrop,
    modifier: Modifier = Modifier,
) {
    val tabs = listOf(
        Tab("首页", Icons.Home),
        Tab("配置", Icons.Tune),
        Tab("应用", Icons.Apps),
        Tab("设置", Icons.Settings),
    )
    val dark = MiuixTheme.colorScheme.background.luminance() <= 0.5f
    val accent = com.ktwo.freqcap.ui.AppSettings.accentForTheme()
    val idle = MiuixTheme.colorScheme.onSurfaceContainerVariant

    Box(
        modifier = modifier
            .fillMaxWidth()
            .navigationBarsPadding()
            .padding(bottom = 14.dp),
        contentAlignment = Alignment.Center,
    ) {
        // Catalog LiquidBottomTabs：面板 + 滑动药丸指示器（内部自带动画与液态玻璃）
        // 注意：selectedTabIndex 必须是**稳定的 lambda**，否则内部 remember(selectedTabIndex) 会重置索引，
        // 单击时药丸只会瞬移/不动（拖动正常、点按不跟手的 bug 正是这个原因）
        val tabState = androidx.compose.runtime.rememberUpdatedState(tab)
        val selectedProvider = remember { { tabState.value } }
        if (!com.ktwo.freqcap.ui.AppSettings.glassOn) {
            // 关掉液态玻璃：退回普通胶囊，不再做任何 backdrop 采样
            Box(
                modifier = Modifier
                    .widthIn(max = 460.dp)
                    .fillMaxWidth(0.92f)
                    .clip(RoundedCornerShape(32.dp))
                    .background(MiuixTheme.colorScheme.surfaceContainer)
                    .border(1.dp, MiuixTheme.colorScheme.outline.copy(alpha = 0.4f), RoundedCornerShape(32.dp))
                    .padding(horizontal = 6.dp, vertical = 8.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    tabs.forEachIndexed { index, t ->
                        val active = index == tab
                        Column(
                            modifier = Modifier
                                .weight(1f)
                                .clip(RoundedCornerShape(26.dp))
                                .background(
                                    if (active) accent.copy(alpha = 0.12f) else Color.Transparent
                                )
                                .clickable { onTab(index) }
                                .padding(vertical = 6.dp),
                            horizontalAlignment = Alignment.CenterHorizontally,
                        ) {
                            Icon(
                                imageVector = t.icon,
                                contentDescription = t.label,
                                tint = if (active) accent else idle,
                                modifier = Modifier.size(22.dp),
                            )
                            Spacer(Modifier.height(2.dp))
                            Text(
                                text = t.label,
                                fontSize = 11.sp,
                                fontWeight = FontWeight.SemiBold,
                                color = if (active) accent else idle,
                                maxLines = 1,
                            )
                        }
                    }
                }
            }
        } else {
        LiquidBottomTabs(
            selectedTabIndex = selectedProvider,
            onTabSelected = onTab,
            backdrop = backdrop,
            tabsCount = tabs.size,
            modifier = Modifier
                .widthIn(max = 460.dp)
                .fillMaxWidth(0.92f),
            accentColorOverride = accent,   // 指示器跟随主题色
        ) {
            tabs.forEachIndexed { index, t ->
                val active = index == tab
                LiquidBottomTab(
                    onClick = { onTab(index) },
                ) {
                    Box {
                        Icon(
                            imageVector = t.icon,
                            contentDescription = t.label,
                            tint = if (active) accent else idle,
                            modifier = Modifier.size(22.dp),
                        )
                        if (index == 0 && statusOk) {
                            Box(
                                modifier = Modifier
                                    .align(Alignment.TopEnd)
                                    .size(6.dp)
                                    .clip(CircleShape)
                                    .background(Tok.Green),
                            )
                        }
                    }
                    Text(
                        text = t.label,
                        fontSize = 11.sp,
                        fontWeight = FontWeight.SemiBold,
                        color = if (active) accent else idle,
                        maxLines = 1,
                    )
                }
            }
        }
        }
    }
}
