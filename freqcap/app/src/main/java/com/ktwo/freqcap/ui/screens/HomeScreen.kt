package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.data.Freshness
import com.ktwo.freqcap.data.Status
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ChoiceDialog
import com.ktwo.freqcap.ui.EmptyState
import com.ktwo.freqcap.ui.FooterText
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.MonoBox
import com.ktwo.freqcap.ui.PrimaryBtn
import com.ktwo.freqcap.ui.ScreenColumn
import com.ktwo.freqcap.ui.SecondaryBtn
import com.ktwo.freqcap.ui.SelectField
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SmallButton
import com.ktwo.freqcap.ui.Tag
import com.ktwo.freqcap.ui.Tok
import com.ktwo.freqcap.ui.WeightedRow
import com.ktwo.freqcap.util.Fmt
import top.yukonga.miuix.kmp.basic.Switch
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.MiuixTheme

/** 日志行数可选项（§2.2：100 / 200 / 500，默认 200）。 */
private val LogLineOptions = listOf(100, 200, 500)

@Composable
fun HomeScreen(vm: AppVm) {
    val status by vm.status.collectAsStateWithLifecycle()
    val freshness by vm.statusFreshness.collectAsStateWithLifecycle()
    val statusAge by vm.statusAgeSec.collectAsStateWithLifecycle()
    val homeLoading by vm.homeLoading.collectAsStateWithLifecycle()
    val logText by vm.logText.collectAsStateWithLifecycle()
    val logLines by vm.logLines.collectAsStateWithLifecycle()
    val autoRefresh by vm.autoRefresh.collectAsStateWithLifecycle()
    val lastRefresh by vm.lastRefresh.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()

    var showLogMenu by remember { mutableStateOf(false) }

    // 首次进入即打开 3 秒轮询（§2.2 自动刷新默认开）。
    LaunchedEffect(Unit) { vm.setAutoRefresh(true) }

    ScreenColumn(vm) {
        // ── 卡片：运行状态 ───────────────────────────────────────────────
        SettingCard(
            title = "运行状态",
            icon = Icons.Bolt,
            trailing = { StateTag(status, freshness) },
        ) {
            val st = status
            if (homeLoading && st == null) {
                EmptyState(listOf("加载中…"))
            } else {
                WeightedRow {
                    DeviceCell(
                        label = "当前状态",
                        value = Fmt.currentStateText(st),
                        modifier = Modifier.weight(1f),
                    )
                    DeviceCell(
                        label = "GPU",
                        value = st?.gpuResult?.ifEmpty { "—" } ?: "—",
                        modifier = Modifier.weight(1f),
                    )
                }
                Spacer(Modifier.height(10.dp))
                WeightedRow {
                    DeviceCell(
                        label = "守护进程",
                        value = if (st != null && st.alive) "PID " + st.pid else "未运行",
                        modifier = Modifier.weight(1f),
                    )
                    DeviceCell(
                        label = "SoC",
                        value = st?.soc?.ifEmpty { "—" } ?: "—",
                        modifier = Modifier.weight(1f),
                    )
                }
                Spacer(Modifier.height(10.dp))
                WeightedRow {
                    // 引擎：脚本引擎功能少，这里直接标出来，免得功能"配了没效果"
                    DeviceCell(
                        label = "运行引擎",
                        value = when (st?.engine) {
                            "sh" -> "脚本"
                            null -> "—"
                            else -> "二进制"
                        },
                        modifier = Modifier.weight(1f),
                    )
                    DeviceCell(
                        label = "屏幕",
                        value = if (st?.screen == "off") "息屏" else "亮屏",
                        modifier = Modifier.weight(1f),
                    )
                }
                Spacer(Modifier.height(14.dp))
                WeightedRow {
                    SecondaryBtn(
                        text = "刷新",
                        modifier = Modifier.weight(1f),
                    ) { vm.refreshHome(manual = true) }
                    PrimaryBtn(
                        text = "重启守护",
                        modifier = Modifier.weight(1f),
                        enabled = !busy,
                    ) { vm.restartDaemon() }
                }
            }
        }

        // ── 卡片：前台检测 / 应用检测 ─────────────────────────────────────
        ForegroundCard(vm)

        // ── 卡片：运行日志 ───────────────────────────────────────────────
        SettingCard(
            title = "运行日志",
            icon = Icons.Terminal,
            trailing = { SmallButton("刷新") { vm.refreshHome(manual = true) } },
        ) {
            MonoBox(if (logText.isEmpty()) "暂无日志" else logText)
            Spacer(Modifier.height(12.dp))
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Box(modifier = Modifier.weight(1f)) {
                    SelectField(text = "$logLines 行") { showLogMenu = true }
                }
                Spacer(Modifier.width(12.dp))
                Text(
                    text = "自动刷新",
                    fontSize = 13.sp,
                    color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                )
                Spacer(Modifier.width(8.dp))
                Switch(checked = autoRefresh, onCheckedChange = { vm.setAutoRefresh(it) })
            }
        }

        // ── 卡片：工作原理 ───────────────────────────────────────────────
        SettingCard(title = "工作原理", icon = Icons.Chip) {
            CardDesc(
                "常态按百分比锁定 CPU / GPU 上限；检测到游戏在前台时解锁频率并把节点权限交给系统，退出后按宽限时间复位。修改配置后需重启守护进程生效。"
            )
        }

        // ── 页脚 ────────────────────────────────────────────────────────
        if (lastRefresh.isNotEmpty() || freshness != Freshness.Fresh) {
            FooterText(
                buildString {
                    if (lastRefresh.isNotEmpty()) append("上次刷新 ").append(lastRefresh)
                    when (freshness) {
                        Freshness.Stale -> append(" · 数据已过期（${statusAge} 秒未更新）")
                        Freshness.Unknown -> append(" · 尚未读取成功")
                        Freshness.Fresh -> Unit
                    }
                }
            )
        }
    }

    ChoiceDialog(
        show = showLogMenu,
        title = "日志行数",
        options = LogLineOptions.map { "$it 行" },
        selected = LogLineOptions.indexOf(logLines).coerceAtLeast(0),
        onPick = { vm.setLogLines(LogLineOptions[it]) },
        onDismiss = { showLogMenu = false },
    )
}

/** 2×2 网格里的小方块（§2.1 device-grid）。 */
@Composable
private fun DeviceCell(label: String, value: String, modifier: Modifier = Modifier) {
    Column(
        modifier = modifier
            // 四个检测框必须等高：值有单行/多行时高度会不一致，这里统一最小高度
            .heightIn(min = 78.dp)
            .clip(RoundedCornerShape(14.dp))
            .background(MiuixTheme.colorScheme.surfaceContainerHigh)
            .border(1.dp, MiuixTheme.colorScheme.outline, RoundedCornerShape(14.dp))
            .padding(horizontal = 14.dp, vertical = 12.dp),
        verticalArrangement = Arrangement.Center,
    ) {
        Text(
            text = label,
            fontSize = 12.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainerHigh,
        )
        Spacer(Modifier.height(6.dp))
        Text(
            text = value,
            fontSize = 15.sp,
            fontWeight = FontWeight.SemiBold,
            color = MiuixTheme.colorScheme.onSurfaceContainer,
        )
    }
}

/** 「运行状态」卡片右上角标签（§2.1 状态标签配色）。 */
@Composable
private fun StateTag(status: Status?, freshness: Freshness) {
    val muted = MiuixTheme.colorScheme.onSurfaceContainerVariant
    val mutedBg = MiuixTheme.colorScheme.surfaceContainerHigh
    if (freshness == Freshness.Stale) {
        Tag(text = "数据过期", fg = Tok.Amber, bg = Tok.Amber.copy(alpha = 0.14f))
        return
    }
    if (freshness == Freshness.Unknown) {
        Tag(text = "未知", fg = muted, bg = mutedBg)
        return
    }
    val fg = when {
        status == null -> muted
        !status.alive -> Tok.Red
        status.paused -> muted
        status.state == "game" -> com.ktwo.freqcap.ui.AppSettings.accentForTheme()
        else -> Tok.Green
    }
    val bg = when {
        status == null -> mutedBg
        !status.alive -> Tok.Red.copy(alpha = 0.14f)
        status.paused -> mutedBg
        status.state == "game" -> com.ktwo.freqcap.ui.AppSettings.accentForTheme().copy(alpha = 0.14f)
        else -> Tok.Green.copy(alpha = 0.14f)
    }
    Tag(text = Fmt.stateTagText(status), fg = fg, bg = bg)
}


/** 卡片「前台检测」：App 自己读系统前台窗口，判定命中的名单与场景。 */
@Composable
private fun ForegroundCard(vm: AppVm) {
    val fg by vm.foreground.collectAsStateWithLifecycle()
    val detectOn by vm.detectOn.collectAsStateWithLifecycle()
    val apps by vm.apps.collectAsStateWithLifecycle()
    val games by vm.games.collectAsStateWithLifecycle()

    val stats = remember(apps, games) { vm.appStats }
    val listsReady = vm.listsReady

    SettingCard(
        title = "前台检测",
        icon = Icons.Search,
        trailing = {
            SmallButton("刷新") {
                vm.startDetectLoop()
                vm.detectNow()
            }
        },
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            if (fg.pkg.isNotEmpty()) {
                com.ktwo.freqcap.ui.AppIcon(pkg = fg.pkg, label = fg.label, size = 44.dp)
                Spacer(Modifier.width(12.dp))
            }
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = when {
                        fg.pkg.isNotEmpty() -> fg.label.ifEmpty { fg.pkg }
                        fg.error.isNotEmpty() -> fg.error
                        fg.label.isNotEmpty() -> fg.label
                        else -> "读取中…"
                    },
                    fontSize = 15.sp,
                    fontWeight = FontWeight.SemiBold,
                    color = MiuixTheme.colorScheme.onSurfaceContainer,
                )
                if (fg.pkg.isNotEmpty()) {
                    Text(
                        text = fg.pkg + if (fg.isPip) " · 小窗" else "",
                        fontSize = 12.sp,
                        color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                    )
                }
            }
            val (tagText, tagFg, tagBg) = when (fg.scene) {
                "游戏" -> Triple("游戏", Tok.Green, Tok.Green.copy(alpha = 0.14f))
                "待判定" -> Triple("待判定", Tok.Amber, Tok.Amber.copy(alpha = 0.16f))
                "未命中" -> Triple("未命中", MiuixTheme.colorScheme.onSurfaceContainerVariant, MiuixTheme.colorScheme.surfaceContainerHigh)
                "非游戏" -> Triple("非游戏", MiuixTheme.colorScheme.onSurfaceContainerVariant, MiuixTheme.colorScheme.surfaceContainerHigh)
                "" -> Triple("—", MiuixTheme.colorScheme.onSurfaceContainerVariant, MiuixTheme.colorScheme.surfaceContainerHigh)
                else -> Triple(fg.scene, com.ktwo.freqcap.ui.AppSettings.accentForTheme(), com.ktwo.freqcap.ui.AppSettings.accentForTheme().copy(alpha = 0.12f))
            }
            Tag(text = tagText, fg = tagFg, bg = tagBg)
        }

        Spacer(Modifier.height(12.dp))
        WeightedRow {
            DeviceCell(label = "屏幕", value = if (fg.screenOn) "亮屏" else "息屏", modifier = Modifier.weight(1f))
            DeviceCell(
                label = "检测耗时",
                value = if (fg.costMs > 0) "${fg.costMs} ms" else "—",
                modifier = Modifier.weight(1f),
            )
        }
        Spacer(Modifier.height(10.dp))
        WeightedRow {
            DeviceCell(
                label = "检测来源",
                value = fg.source.ifEmpty { "—" },
                modifier = Modifier.weight(1f),
            )
            DeviceCell(label = "更新时间", value = fg.at.ifEmpty { "—" }, modifier = Modifier.weight(1f))
        }

        Spacer(Modifier.height(12.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = "自动检测",
                    fontSize = 15.sp,
                    color = MiuixTheme.colorScheme.onSurfaceContainer,
                )
                Text(
                    text = "前台守护 fgd 优先，未运行时回退亮屏 0.6 秒轮询",
                    fontSize = 12.sp,
                    color = MiuixTheme.colorScheme.onSurfaceContainerHigh,
                )
            }
            Switch(checked = detectOn, onCheckedChange = { vm.setDetectOn(it) })
        }

        Spacer(Modifier.height(12.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                text = "应用检测",
                fontSize = 15.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainer,
                modifier = Modifier.weight(1f),
            )
            Text(
                text = if (!listsReady) "名单加载中…"
                else "已安装 ${stats.total} · 命中 ${stats.hit} · 未命中 ${stats.miss}",
                fontSize = 12.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
            )
        }
        Spacer(Modifier.height(6.dp))
        val st = vm.status.collectAsStateWithLifecycle().value
        val moduleScene = when {
            st == null -> ""
            !st.alive -> "未运行"
            st.paused -> "已暂停"
            st.state == "game" -> "游戏"
            else -> Fmt.sceneSuffix(st.scene).removePrefix(" · ").ifEmpty { "日用" }
        }
        if (moduleScene.isNotEmpty()) {
            val mine = if (fg.scene.isEmpty()) "—" else fg.scene
            val same = when {
                mine == "待判定" || mine == "—" -> true
                mine == moduleScene -> true
                (mine == "未命中" || mine == "非游戏") && (moduleScene == "日用" || moduleScene == "息屏") -> true
                moduleScene == "游戏" && mine == "游戏" -> true
                else -> false
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    text = "模块侧判定",
                    fontSize = 13.sp,
                    color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                    modifier = Modifier.weight(1f),
                )
                Text(
                    text = moduleScene,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.SemiBold,
                    color = MiuixTheme.colorScheme.onSurfaceContainer,
                )
                Spacer(Modifier.width(8.dp))
                Tag(
                    text = if (same) "一致" else "不一致",
                    fg = if (same) Tok.Green else Tok.Amber,
                    bg = if (same) Tok.Green.copy(alpha = 0.14f) else Tok.Amber.copy(alpha = 0.16f),
                )
            }
            Spacer(Modifier.height(6.dp))
        }
        CardDesc("前台由模块守护 fgd 统一检测，App / 二进制引擎 / 脚本引擎都读同一份 run/app_fg。")
    }
}
