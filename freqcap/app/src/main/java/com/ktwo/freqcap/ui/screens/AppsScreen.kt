package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.data.AppEntry
import com.ktwo.freqcap.ui.AppIcon
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.EmptyState
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.PrimaryBtn
import com.ktwo.freqcap.ui.ScreenColumn
import com.ktwo.freqcap.ui.SecondaryBtn
import com.ktwo.freqcap.ui.SectionTitle
import com.ktwo.freqcap.ui.SegRow
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SmallButton
import com.ktwo.freqcap.ui.Tag
import com.ktwo.freqcap.ui.Tok
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.withTimeoutOrNull
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.basic.TextField
import top.yukonga.miuix.kmp.theme.MiuixTheme

/**
 * 应用页（Tab 3，§4）：区块标题 + 7 分类分段选择 → 「游戏」两张卡 / 6 个场景各两张卡。
 * 文案照抄 WebUI 原文（含 `…` 与全角括号）。
 */

/** 分类：中文文案 + 内部值（顺序与 §4.1 表格一致）。 */
private class AppCategory(val label: String, val value: String)

private val Categories = listOf(
    AppCategory("游戏", "game"),
    AppCategory("视频", "media"),
    AppCategory("音乐", "music"),
    AppCategory("社交", "social"),
    AppCategory("阅读", "reading"),
    AppCategory("导航", "navigation"),
    AppCategory("相机", "camera"),
)

private const val SearchHint = "搜索应用名称或包名…"
private const val MaxResults = 15

/** 命中排序：正好等于包名全串的排最前，其余保持原顺序。 */
private fun rank(entries: List<AppEntry>, query: String): List<AppEntry> {
    val q = query.trim()
    if (q.isEmpty()) return entries
    val key = q.lowercase()
    val hit = entries.filter { it.pkg.lowercase().contains(key) || it.label.lowercase().contains(key) }
    val exact = hit.filter { it.pkg.equals(q, ignoreCase = true) }
    val rest = hit.filterNot { it.pkg.equals(q, ignoreCase = true) }
    return exact + rest
}

/** 游戏页搜索：输入为空不出结果（§4.2.2）。 */
private fun gameResults(apps: List<AppEntry>, query: String): List<AppEntry> =
    if (query.isBlank()) emptyList() else rank(apps, query).take(MaxResults)

/** 场景页搜索：排除已在场景名单里的包；无搜索词时给前 15 条（§4.3.2）。 */
private fun sceneResults(apps: List<AppEntry>, exclude: Set<String>, query: String): List<AppEntry> {
    val pool = if (exclude.isEmpty()) apps else apps.filterNot { it.pkg in exclude }
    return rank(pool, query).take(MaxResults)
}

@Composable
fun AppsScreen(vm: AppVm) {
    var catIndex by remember { mutableIntStateOf(0) }
    val cat = Categories[catIndex]

    // 首次进入拉游戏名单；切到场景分类时拉场景包名。
    LaunchedEffect(Unit) { vm.loadGames() }
    LaunchedEffect(cat.value) { if (cat.value != "game") vm.loadScene() }

    ScreenColumn(vm) {
        SectionTitle("应用场景包名")
        SettingCard {
            CardDesc("游戏沿用原名单与 FAS 配置；视频/音乐/社交/阅读/导航/相机用于场景化日用限频。")
            ColGap(10)
            SegRow(Categories.map { it.label }, catIndex) { catIndex = it }
        }
        if (cat.value == "game") {
            GamePkgGroup(vm)
            GameAddCard(vm)
        } else {
            ScenePkgGroup(vm, cat.value, cat.label)
            SceneAddCard(vm, cat.value, cat.label)
        }
    }
}

// ── 游戏分类 ─────────────────────────────────────────────────────────────

/** 卡片「游戏名单」（§4.2.1）。 */
@Composable
private fun GamePkgGroup(vm: AppVm) {
    val games by vm.games.collectAsStateWithLifecycle()
    val apps by vm.apps.collectAsStateWithLifecycle()

    var ready by remember { mutableStateOf(vm.listsReady) }
    var bucket by remember { mutableIntStateOf(0) }

    // 名单请求由 AppsScreen 的 LaunchedEffect(Unit) 发出；这里只等首个非空快照
    //（或 2 秒兜底），期间计数显示「… 个」、列表显示「加载中…」。
    LaunchedEffect(Unit) {
        // 等名单真正加载完（不是「空的就绪」），最多 8 秒兜底
        withTimeoutOrNull(8000L) { vm.games.first { vm.listsReady } }
        ready = true
        // 幂等：games_list 失败时 loadGames 不会触发应用列表扫描，这里补一次。
        vm.ensureApps()
    }

    val installedSet = remember(apps) { apps.mapTo(HashSet()) { it.pkg } }
    val hasApps = apps.isNotEmpty()
    val installed = games.filter { it in installedSet }
    val missing = games.filterNot { it in installedSet }
    val shown = when {
        !hasApps -> games
        bucket == 0 -> installed
        else -> missing
    }

    SettingCard(
        title = "游戏名单",
        icon = Icons.Apps,
        trailing = {
            Tag(
                text = if (ready) "${games.size} 个" else "… 个",
                fg = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                bg = MiuixTheme.colorScheme.surfaceContainerHigh,
            )
        },
    ) {
        if (games.isNotEmpty() && hasApps) {
            SegRow(listOf("已安装 (${installed.size})", "未安装 (${missing.size})"), bucket) { bucket = it }
            ColGap(10)
        }
        if (!ready) {
            EmptyState(listOf("加载中…"))
        } else if (games.isEmpty()) {
            EmptyState(listOf("还没有添加游戏", "在下方搜索应用名称或包名来添加"))
        } else if (shown.isEmpty()) {
            val installedBucket = hasApps && bucket == 0
            EmptyState(listOf(if (installedBucket) "已安装的游戏为空" else "没有未安装的包名"))
            if (installedBucket && missing.isNotEmpty()) {
                CenteredButton("查看未安装 (${missing.size})") { bucket = 1 }
            }
        } else {
            for (pkg in shown) {
                AppRow(pkg = pkg, label = vm.labelOf(pkg)) { RemoveBtn { vm.delGame(pkg) } }
                if (pkg != shown.last()) ColGap(8)
            }
        }
        ColGap(12)
        CardDesc("命中名单的前台应用将统一进入游戏模式：解锁频率并把节点权限交给系统。")
    }
}

/** 卡片「添加游戏」（§4.2.2）。 */
@Composable
private fun GameAddCard(vm: AppVm) {
    val apps by vm.apps.collectAsStateWithLifecycle()
    val appsLoading by vm.appsLoading.collectAsStateWithLifecycle()
    val appsFailed by vm.appsFailed.collectAsStateWithLifecycle()
    val games by vm.games.collectAsStateWithLifecycle()

    var query by remember { mutableStateOf("") }
    val added = remember(games) { games.toHashSet() }
    val results = remember(apps, query) { gameResults(apps, query) }

    SettingCard(
        title = "添加游戏",
        icon = Icons.Search,
        trailing = { SmallButton("刷新名单") { vm.loadGames(force = true) } },
    ) {
        SearchField(query) { query = it }
        ColGap(12)
        if (appsLoading) {
            CardDesc("正在加载应用列表（首次约需数秒）…")
        } else if (appsFailed) {
            CardDesc("应用列表加载失败，可直接输入完整包名添加")
            if (query.trim().length >= 2) {
                ColGap(10)
                PrimaryBtn("直接添加包名") { vm.addGame(query.trim()) }
            }
        } else if (query.isBlank()) {
            // 输入为空不出结果。
        } else if (results.isEmpty()) {
            EmptyState(listOf("没有匹配的应用"))
        } else {
            for (e in results) {
                AppRow(pkg = e.pkg, label = e.label) {
                    if (e.pkg in added) {
                        Tag(
                            text = "已添加",
                            fg = Tok.Green,
                            bg = Tok.Green.copy(alpha = 0.14f),
                        )
                    } else {
                        AddBtn { vm.addGame(e.pkg) }
                    }
                }
                if (e != results.last()) ColGap(8)
            }
        }
    }
}

// ── 场景分类（视频 / 音乐 / 社交 / 阅读 / 导航 / 相机）────────────────────

/** 卡片「{场景名}名单」（§4.3.1）。 */
@Composable
private fun ScenePkgGroup(vm: AppVm, scene: String, sceneName: String) {
    val scenePkgs by vm.scenePkgs.collectAsStateWithLifecycle()
    val apps by vm.apps.collectAsStateWithLifecycle()

    var bucket by remember(scene) { mutableIntStateOf(0) }

    // 让 scenePkgs 的每次变化都参与重组（sceneList 读的是同一份快照）。
    val pkgs = remember(scenePkgs, scene) { vm.sceneList(scene) }
    val installedSet = remember(apps) { apps.mapTo(HashSet()) { it.pkg } }
    val hasApps = apps.isNotEmpty()
    val installed = pkgs.filter { it in installedSet }
    val missing = pkgs.filterNot { it in installedSet }
    val shown = when {
        !hasApps -> pkgs
        bucket == 0 -> installed
        else -> missing
    }

    SettingCard(
        title = "${sceneName}名单",
        trailing = {
            Tag(
                text = "${pkgs.size} 个",
                fg = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                bg = MiuixTheme.colorScheme.surfaceContainerHigh,
            )
        },
    ) {
        if (pkgs.isNotEmpty() && hasApps) {
            SegRow(listOf("已安装 (${installed.size})", "未安装 (${missing.size})"), bucket) { bucket = it }
            ColGap(10)
        }
        if (shown.isEmpty()) {
            EmptyState(listOf(if (hasApps && bucket == 0) "该场景暂无已安装应用" else "没有未安装的包名"))
        } else {
            for (pkg in shown) {
                AppRow(pkg = pkg, label = vm.labelOf(pkg)) { SceneRemoveBtn { vm.delScenePkg(scene, pkg) } }
                if (pkg != shown.last()) ColGap(8)
            }
        }
        ColGap(12)
        CardDesc("命中该场景的前台应用，会在日用封顶之上再按场景比例下压频率上限。")
    }
}

/** 卡片「添加应用到{场景名}」（§4.3.2）。 */
@Composable
private fun SceneAddCard(vm: AppVm, scene: String, sceneName: String) {
    val apps by vm.apps.collectAsStateWithLifecycle()
    val scenePkgs by vm.scenePkgs.collectAsStateWithLifecycle()

    var query by remember { mutableStateOf("") }
    val results = remember(apps, scenePkgs, query, scene) {
        sceneResults(apps, vm.sceneList(scene).toHashSet(), query)
    }

    SettingCard(
        title = "添加应用到$sceneName",
        icon = Icons.Search,
        trailing = { SmallButton("刷新") { vm.loadScene() } },
    ) {
        SearchField(query) { query = it }
        ColGap(12)
        if (results.isEmpty()) {
            EmptyState(listOf(if (query.isNotBlank()) "没有匹配的应用" else "应用列表加载中"))
        } else {
            for (e in results) {
                AppRow(pkg = e.pkg, label = e.label) { AddBtn { vm.addScenePkg(scene, e.pkg) } }
                if (e != results.last()) ColGap(8)
            }
        }
    }
}

// ── 复用行组件 ───────────────────────────────────────────────────────────

/** 统一列表行：44 图标 + 名称 / 包名 + 右侧动作（§9.5.3 的 `AppRow`）。 */
@Composable
private fun AppRow(pkg: String, label: String, action: @Composable () -> Unit) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(16.dp))
            .background(MiuixTheme.colorScheme.surfaceContainerHigh)
            .border(1.dp, MiuixTheme.colorScheme.outline, RoundedCornerShape(16.dp))
            .padding(horizontal = 12.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        AppIcon(pkg = pkg, label = label, size = 44.dp)
        Spacer(Modifier.width(12.dp))
        Column(modifier = Modifier.weight(1f)) {
            Text(
                text = label.ifBlank { pkg },
                fontSize = 15.sp,
                fontWeight = FontWeight.SemiBold,
                color = MiuixTheme.colorScheme.onSurfaceContainer,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            Spacer(Modifier.height(2.dp))
            Text(
                text = pkg,
                fontSize = 12.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
        Spacer(Modifier.width(10.dp))
        action()
    }
}

/** 38 圆形按钮底座。 */
@Composable
private fun CircleIconBtn(tint: Color, onClick: () -> Unit, content: @Composable () -> Unit) {
    Box(
        modifier = Modifier
            .size(38.dp)
            .clip(CircleShape)
            .background(tint.copy(alpha = 0.10f))
            .border(1.dp, tint.copy(alpha = 0.55f), CircleShape)
            .clickable { onClick() },
        contentAlignment = Alignment.Center,
    ) {
        content()
    }
}

/** 游戏名单：垃圾桶移除按钮。 */
@Composable
private fun RemoveBtn(onClick: () -> Unit) {
    CircleIconBtn(tint = Tok.Red, onClick = onClick) {
        Icon(
            imageVector = Icons.Delete,
            contentDescription = "移除",
            tint = Tok.Red,
            modifier = Modifier.size(18.dp),
        )
    }
}

/** 场景名单：纯文本 `×` 移除按钮（不是垃圾桶图标）。 */
@Composable
private fun SceneRemoveBtn(onClick: () -> Unit) {
    CircleIconBtn(tint = Tok.Red, onClick = onClick) {
        Text(text = "×", fontSize = 18.sp, color = Tok.Red)
    }
}

/** 搜索结果：圆形「+」添加按钮。 */
@Composable
private fun AddBtn(onClick: () -> Unit) {
    val accent = com.ktwo.freqcap.ui.AppSettings.accentForTheme()
    CircleIconBtn(tint = accent, onClick = onClick) {
        Icon(
            imageVector = Icons.Add,
            contentDescription = "添加",
            tint = accent,
            modifier = Modifier.size(18.dp),
        )
    }
}

/** 空状态里的居中按钮。 */
@Composable
private fun CenteredButton(text: String, onClick: () -> Unit) {
    Column(modifier = Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally) {
        SecondaryBtn(text = text, onClick = onClick)
    }
}

/** 自绘搜索栏：放大镜 + 输入框 + 有输入时的圆形清空按钮。 */
@Composable
private fun SearchField(query: String, onQueryChange: (String) -> Unit) {
    TextField(
        value = query,
        onValueChange = onQueryChange,
        label = SearchHint,
        useLabelAsPlaceholder = true,
        singleLine = true,
        cornerRadius = 30.dp,
        leadingIcon = {
            Icon(
                imageVector = Icons.Search,
                contentDescription = null,
                tint = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                modifier = Modifier.padding(horizontal = 12.dp).size(18.dp),
            )
        },
        trailingIcon = {
            if (query.isNotEmpty()) {
                Box(
                    modifier = Modifier
                        .size(30.dp)
                        .clip(CircleShape)
                        .clickable { onQueryChange("") },
                    contentAlignment = Alignment.Center,
                ) {
                    Icon(
                        imageVector = Icons.Clear,
                        contentDescription = "清空",
                        tint = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                        modifier = Modifier.size(16.dp),
                    )
                }
            }
        },
        modifier = Modifier.fillMaxWidth(),
    )
}
