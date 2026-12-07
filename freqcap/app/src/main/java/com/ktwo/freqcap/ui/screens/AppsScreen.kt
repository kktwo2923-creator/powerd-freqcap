package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.data.AppEntry
import com.ktwo.freqcap.data.AppPolicy
import com.ktwo.freqcap.data.installedAppsWithPolicies
import com.ktwo.freqcap.data.policyFor
import com.ktwo.freqcap.data.searchAppInventory
import com.ktwo.freqcap.ui.AppIcon
import com.ktwo.freqcap.ui.AppPolicyFeedback
import com.ktwo.freqcap.ui.AppSettings
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.EmptyState
import com.ktwo.freqcap.ui.HintText
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.PageHeader
import com.ktwo.freqcap.ui.SectionTitle
import com.ktwo.freqcap.ui.SegRow
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SmallButton
import com.ktwo.freqcap.ui.Tok
import com.ktwo.freqcap.ui.badgeKind
import com.ktwo.freqcap.util.Fmt
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.basic.TextField
import top.yukonga.miuix.kmp.theme.MiuixTheme

@Composable
fun AppsScreen(vm: AppVm) {
    val inventory by vm.appInventory.collectAsStateWithLifecycle()
    val state by vm.appPolicies.collectAsStateWithLifecycle()
    val telemetry by vm.telemetry.collectAsStateWithLifecycle()
    val prop by vm.prop.collectAsStateWithLifecycle()
    val focus = LocalFocusManager.current
    val listState = rememberLazyListState()
    var query by rememberSaveable { mutableStateOf("") }
    var savedFilter by rememberSaveable { mutableStateOf(0) }
    val filter = if (savedFilter == 2 && !state.supportsBlacklist) 0 else savedFilter
    val configuredOnly = filter == 1
    var expandedPkg by rememberSaveable { mutableStateOf<String?>(null) }

    // The screen leaves composition when switching tabs: always query installed
    // packages on entry, including retrying a previous failed or cached read.
    LaunchedEffect(vm) { vm.loadAppPolicies(force = true) }
    LaunchedEffect(query, filter) { listState.scrollToItem(0) }

    val appliedApps = remember(inventory.apps, state.policies) {
        installedAppsWithPolicies(inventory.apps, state.policies.keys)
    }
    val blacklistApps = remember(appliedApps, state.policies) {
        appliedApps.filter { state.policies[it.pkg] == AppPolicy.Blacklist }
    }
    val pool = when (filter) { 1 -> appliedApps; 2 -> blacklistApps; else -> inventory.apps }
    val shown = remember(pool, query) { searchAppInventory(pool, query) }
    val refreshBusy = inventory.loading || state.loading || state.savingPkg != null

    LazyColumn(
        modifier = Modifier.fillMaxSize().statusBarsPadding().imePadding(),
        contentPadding = PaddingValues(start = Tok.PagePad, end = Tok.PagePad, bottom = 132.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
        state = listState,
    ) {
        item {
            PageHeader(
                badge = Fmt.badgeText(telemetry),
                kind = badgeKind(telemetry),
                version = "版本 " + Fmt.versionText(prop.version),
            )
            SectionTitle("应用策略")
            SettingCard(
                title = "按应用设置",
                icon = Icons.Apps,
                trailing = {
                    SmallButton(
                        text = when {
                            inventory.loading || state.loading -> "刷新中…"
                            inventory.error != null || state.error != null -> "重试"
                            else -> "刷新"
                        },
                        enabled = !refreshBusy,
                    ) { vm.loadAppPolicies(force = true) }
                },
            ) {
                CardDesc("展开应用可选「黑名单 · 系统接管」：在该应用前台时解除 FreqCap 自己的 CPU、GPU 和 WALT 上限，离开后恢复策略。只列已安装应用，无需开启无障碍。")
                if (state.loaded && !state.supportsBlacklist) HintText("当前模块不支持黑名单，请升级配套模块。")
                ColGap(8)
                PolicySearchField(query) {
                    query = it
                    expandedPkg = null
                }
                ColGap(8)
                SegRow(
                    listOf("全部应用", "已设策略 (${appliedApps.size})") +
                        if (state.supportsBlacklist) listOf("黑名单 (${blacklistApps.size})") else emptyList(),
                    filter,
                ) {
                    if (filter != it) {
                        savedFilter = it
                        expandedPkg = null
                    }
                }
                inventory.error?.let {
                    ColGap(8)
                    HintText(
                        if (inventory.loaded) "应用列表读取失败，仍显示上次列表：$it"
                        else "无法读取应用列表：$it",
                    )
                }
                state.error?.let {
                    ColGap(8)
                    HintText(
                        if (state.loaded) "策略刷新失败，仍显示上次快照：$it"
                        else "无法读取策略：$it",
                    )
                }
            }
        }

        if (shown.isEmpty()) {
            item {
                val message = when {
                    inventory.loading || state.loading -> "正在读取应用与策略…"
                    filter == 2 && query.isNotBlank() -> "黑名单中没有匹配的应用。"
                    filter == 2 -> "暂无已安装应用加入黑名单。可到「全部应用」设置。"
                    configuredOnly && query.isNotBlank() -> "没有匹配的已设策略应用，可切换至「全部应用」。"
                    query.isNotBlank() -> "没有匹配的已安装应用。"
                    configuredOnly && state.loaded -> "已安装应用中暂无已设策略的应用。"
                    else -> "暂无可显示的应用。"
                }
                EmptyState(listOf(message))
            }
        }

        items(shown, key = { it.pkg }) { app ->
            val pkg = app.pkg
            PolicyAppRow(
                app = app,
                policy = state.policies.policyFor(pkg).takeIf { state.loaded },
                expanded = pkg == expandedPkg,
                enabled = state.canEdit,
                supportsBlacklist = state.supportsBlacklist,
                saving = state.savingPkg == pkg,
                feedback = state.feedback?.takeIf { it.pkg == pkg },
                onToggle = {
                    focus.clearFocus()
                    expandedPkg = if (expandedPkg == pkg) null else pkg
                },
                onSelect = { vm.setAppPolicy(pkg, it) },
            )
        }
    }
}

@Composable
private fun PolicySearchField(query: String, onChange: (String) -> Unit) {
    val tint = MiuixTheme.colorScheme.onSurfaceContainerVariant
    TextField(
        value = query,
        onValueChange = onChange,
        label = "搜索应用名称或包名…",
        useLabelAsPlaceholder = true,
        singleLine = true,
        cornerRadius = 30.dp,
        leadingIcon = {
            Icon(
                imageVector = Icons.Search,
                contentDescription = null,
                tint = tint,
                modifier = Modifier.padding(horizontal = 12.dp).size(18.dp),
            )
        },
        trailingIcon = {
            if (query.isNotEmpty()) {
                Box(
                    modifier = Modifier.size(48.dp).clip(CircleShape)
                        .clickable(role = Role.Button) { onChange("") },
                    contentAlignment = Alignment.Center,
                ) {
                    Icon(
                        imageVector = Icons.Clear,
                        contentDescription = "清空搜索",
                        tint = tint,
                        modifier = Modifier.size(16.dp),
                    )
                }
            }
        },
        modifier = Modifier.fillMaxWidth(),
    )
}

@Composable
private fun PolicyAppRow(
    app: AppEntry,
    policy: AppPolicy?,
    expanded: Boolean,
    enabled: Boolean,
    supportsBlacklist: Boolean,
    saving: Boolean,
    feedback: AppPolicyFeedback?,
    onToggle: () -> Unit,
    onSelect: (AppPolicy) -> Unit,
) {
    val colors = MiuixTheme.colorScheme
    val accent = AppSettings.accentForTheme()
    val shape = RoundedCornerShape(16.dp)

    Column(
        Modifier.fillMaxWidth().clip(shape).background(colors.surfaceContainerHigh)
            .border(1.dp, colors.outline, shape),
    ) {
        Row(
            Modifier.fillMaxWidth()
                .clickable(
                    role = Role.Button,
                    onClickLabel = if (expanded) "收起策略" else "展开策略",
                    onClick = onToggle,
                )
                .padding(horizontal = 12.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            AppIcon(pkg = app.pkg, label = app.label, size = 44.dp)
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                val hasLabel = app.label.isNotBlank() && app.label != app.pkg
                if (hasLabel) {
                    Text(
                        text = app.label,
                        fontSize = 15.sp,
                        fontWeight = FontWeight.SemiBold,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        color = colors.onSurfaceContainer,
                    )
                }
                Text(
                    text = app.pkg,
                    fontSize = if (hasLabel) 12.sp else 15.sp,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    color = if (hasLabel) colors.onSurfaceContainerVariant else colors.onSurfaceContainer,
                )
                Text(
                    text = policy?.label ?: "策略尚未读取",
                    fontSize = 12.sp,
                    color = if (policy != null && policy != AppPolicy.Default) accent
                    else colors.onSurfaceContainerVariant,
                )
            }
            Spacer(Modifier.width(8.dp))
            Text(if (expanded) "⌃" else "⌄", color = colors.onSurfaceContainerVariant, fontSize = 18.sp)
        }

        if (expanded) {
            Column(Modifier.fillMaxWidth().padding(start = 12.dp, end = 12.dp, bottom = 12.dp)) {
                Text(
                    text = when {
                        saving -> "正在保存并确认…"
                        feedback != null -> feedback.message
                        !enabled -> "正在读取、保存或策略读取失败，暂不可修改。"
                        else -> "选择后立即保存；普通应用会清除旧分类并按配置上限运行。"
                    },
                    fontSize = 12.sp,
                    color = when (feedback?.confirmed) {
                        true -> accent
                        false -> Tok.Red
                        null -> colors.onSurfaceContainerVariant
                    },
                    modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite },
                )
                ColGap(4)
                Column(Modifier.selectableGroup()) {
                    for (option in AppPolicy.entries) {
                        if (option == AppPolicy.Blacklist && !supportsBlacklist) continue
                        val selected = option == policy
                        Row(
                            Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp))
                                .background(if (selected) accent.copy(alpha = 0.12f) else Color.Transparent)
                                .selectable(
                                    selected = selected,
                                    enabled = enabled,
                                    role = Role.RadioButton,
                                    onClick = { if (!selected) onSelect(option) },
                                )
                                .heightIn(min = 48.dp)
                                .padding(horizontal = 10.dp, vertical = 8.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Text(
                                text = option.label,
                                modifier = Modifier.weight(1f),
                                fontSize = 14.sp,
                                color = if (selected) accent else colors.onSurfaceContainer,
                            )
                            if (selected) {
                                Icon(
                                    imageVector = Icons.Check,
                                    contentDescription = null,
                                    tint = accent,
                                    modifier = Modifier.size(16.dp),
                                )
                            }
                        }
                    }
                }
            }
        }
    }
}
