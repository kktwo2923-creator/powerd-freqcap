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
import com.ktwo.freqcap.data.CpuConfigEstimate
import com.ktwo.freqcap.data.Freshness
import com.ktwo.freqcap.data.LimitMode
import com.ktwo.freqcap.data.RuntimeSample
import com.ktwo.freqcap.data.TelemetrySnapshot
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

/** 精简日志默认展示，保留更多行数供需要时排查。 */
private val LogLineOptions = listOf(50, 100, 200)

@Composable
fun HomeScreen(vm: AppVm) {
    val telemetry by vm.telemetry.collectAsStateWithLifecycle()
    val status = telemetry.status
    val freshness = telemetry.freshness
    val liveStatus = telemetry.liveStatus
    val homeLoading by vm.homeLoading.collectAsStateWithLifecycle()
    val logText by vm.logText.collectAsStateWithLifecycle()
    val logLines by vm.logLines.collectAsStateWithLifecycle()
    val autoRefresh by vm.autoRefresh.collectAsStateWithLifecycle()
    val lastRefresh by vm.lastRefresh.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val orig by vm.orig.collectAsStateWithLifecycle()
    val clusters by vm.clusters.collectAsStateWithLifecycle()
    val modeTarget by vm.modeTarget.collectAsStateWithLifecycle()
    val saving by vm.saving.collectAsStateWithLifecycle()
    val waltBusy by vm.waltBusy.collectAsStateWithLifecycle()
    val configuredMode = telemetry.configuredMode ?: LimitMode.fromWire(orig["LIMIT_MODE"])
    var showLogMenu by remember { mutableStateOf(false) }

    ScreenColumn(vm) {
        // ── 卡片：运行状态 ───────────────────────────────────────────────
        SettingCard(
            title = "运行状态",
            icon = Icons.Bolt,
            trailing = { StateTag(telemetry) },
        ) {
            if (homeLoading && status == null) {
                EmptyState(listOf("加载中…"))
            } else {
                WeightedRow {
                    DeviceCell("配置模式", Fmt.modeText(configuredMode), Modifier.weight(1f))
                    DeviceCell(
                        "当前场景",
                        when (telemetry.runtimeSample) {
                            RuntimeSample.Stopped -> "守护未运行"
                            RuntimeSample.Waiting -> "等待采样"
                            else -> if (freshness == Freshness.Stale) "状态已过期"
                                else Fmt.sceneText(status?.scene)
                        },
                        Modifier.weight(1f),
                    )
                }
                if (modeTarget != null) CardDesc("正在切换到「${Fmt.modeText(modeTarget)}」…")
                Spacer(Modifier.height(10.dp))
                WeightedRow {
                    DeviceCell(
                        label = "守护进程",
                        value = when {
                            telemetry.runtimeSample == RuntimeSample.Stopped -> "未运行"
                            telemetry.runtimeSample == RuntimeSample.Waiting -> "等待新样本"
                            freshness == Freshness.Stale -> "状态已过期"
                            liveStatus == null -> "未确认"
                            liveStatus.pid.isBlank() -> "运行中"
                            else -> "PID ${liveStatus.pid}"
                        },
                        modifier = Modifier.weight(1f),
                    )
                    DeviceCell("SoC", status?.soc?.ifBlank { "—" } ?: "—", Modifier.weight(1f))
                }
                // 运行状态固定四格：配置模式、当前场景、守护进程、SoC。
                Spacer(Modifier.height(14.dp))
                WeightedRow {
                    SecondaryBtn("刷新", modifier = Modifier.weight(1f)) {
                        vm.refreshHome(manual = true)
                    }
                    PrimaryBtn(
                        text = "重启守护",
                        modifier = Modifier.weight(1f),
                        enabled = !busy && modeTarget == null && !saving && !waltBusy &&
                            configuredMode != null && configuredMode != LimitMode.Off,
                    ) { vm.restartDaemon() }
                }
            }
        }

        val moduleCode = status?.moduleVersionCode
        if (moduleCode != null && moduleCode < 1407) {
            SettingCard(title = "配套模块需要升级", icon = Icons.Info) {
                val moduleName = Fmt.versionText(vm.prop.collectAsStateWithLifecycle().value.version)
                CardDesc("当前生效模块：$moduleName · 版本代码 $moduleCode。更新配套模块并重启后可使用新版应用列表和状态接口。")
            }
        }

        SmartStatusCard(telemetry, configuredMode)

        SettingCard(title = "各簇 CPU 上限与实测", icon = Icons.Chip) {
            val rows = CpuConfigEstimate.overview(orig, clusters, telemetry)
            CardDesc("全局上限按日用配置估算。命中场景时，以守护目标为准；节点上限和当前频率是设备读数，可能受系统和温控影响。")
            when (liveStatus?.capScope) {
                "app" -> CardDesc("生效策略：应用场景")
                "scene" -> CardDesc("生效策略：自定义场景")
                "global" -> CardDesc("生效策略：全局或息屏默认值")
                "none" -> CardDesc("当前场景不额外限频")
                else -> Unit
            }
            if (liveStatus != null && liveStatus.gpuTargetHz > 0L) {
                CardDesc("GPU 场景目标：${Fmt.freqTextHz(liveStatus.gpuTargetHz)} · 节点上限：${Fmt.freqTextHz(liveStatus.gpuCapHz).ifBlank { "—" }}")
            }
            if (liveStatus?.cpu.isNullOrEmpty()) {
                Spacer(Modifier.height(8.dp))
                CardDesc(when {
                    freshness == Freshness.Stale -> "样本已过期，实时目标及节点读数已隐藏；配置估算仍可查看。"
                    telemetry.runtimeSample == RuntimeSample.Stopped -> "守护未运行；配置估算仍可查看，暂无实时读数。"
                    telemetry.runtimeSample == RuntimeSample.Waiting -> "等待守护采样；配置估算仍可查看。"
                    liveStatus != null -> "当前模块未提供 CPU 节点读数；配置估算仍可查看。"
                    else -> "尚未取得有效实时读数；配置估算仍可查看。"
                })
            }
            if (rows.isEmpty()) CardDesc("暂未检测到 CPU 簇，且守护没有提供 CPU 数据。")
            for (row in rows) {
                Spacer(Modifier.height(10.dp))
                Text(row.pol, fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
                val configured = Fmt.freqTextKhz(row.configuredKhz ?: 0L).ifBlank { "未知" }
                val percent = row.configuredPct?.let { "（配置 $it%）" }.orEmpty()
                val source = if (row.configuredFromCore) "（守护报告）" else if (row.configuredKhz != null) "（本地估算）" else ""
                CardDesc("全局上限：$configured$percent$source")
                val top = clusters?.cpu?.firstOrNull { it.pol == row.pol }?.ceilingKhz ?: 0L
                val target = row.sceneTargetKhz ?: 0L
                val label = if (top > 0L && target > 0L) Fmt.sceneLabel(target, top) else Fmt.freqTextKhz(target)
                CardDesc("守护目标：${label.ifBlank { "—" }}")
                CardDesc("节点上限：${Fmt.freqTextKhz(row.nodeMaxKhz ?: 0L).ifBlank { "—" }} · 当前：${Fmt.freqTextKhz(row.currentKhz ?: 0L).ifBlank { "—" }}")
                row.capState?.let { CardDesc(Fmt.cpuCapText(it)) }
            }
            if (rows.any { it.configuredKhz == null }) {
                CardDesc("配置上限未知：需已保存的百分比及对应簇的频点表；不以场景目标或节点上限反推。")
            }
        }

        // ── 卡片：前台检测 / 应用检测 ─────────────────────────────────────
        ForegroundCard(vm, telemetry)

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
                "普通应用使用全局策略。场景中选定的频点独立生效，自动档沿用原策略。100% 表示不额外限制该项，不会强制满频。系统和温控限制仍优先，游戏和豁免应用交还系统。"
            )
        }

        // ── 页脚 ────────────────────────────────────────────────────────
        if (lastRefresh.isNotEmpty() || freshness != Freshness.Fresh) {
            FooterText(
                buildString {
                    if (lastRefresh.isNotEmpty()) append("日志更新 ").append(lastRefresh)
                    when (freshness) {
                        Freshness.Stale -> append(" · 样本已过期（${telemetry.ageSec} 秒前采样）")
                        Freshness.Unknown -> if (telemetry.runtimeSample != RuntimeSample.Stopped) append(" · 无有效采样") else Unit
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
private fun StateTag(sample: TelemetrySnapshot) {
    val status = sample.liveStatus
    val freshness = sample.freshness
    val muted = MiuixTheme.colorScheme.onSurfaceContainerVariant
    val mutedBg = MiuixTheme.colorScheme.surfaceContainerHigh
    if (freshness == Freshness.Stale) {
        Tag(text = "数据过期", fg = Tok.Amber, bg = Tok.Amber.copy(alpha = 0.14f))
        return
    }
    if (freshness == Freshness.Unknown) {
        Tag(text = Fmt.badgeText(sample), fg = muted, bg = mutedBg)
        return
    }
    val fg = when {
        status == null -> muted
        !status.alive -> Tok.Red
        status.paused || status.limitMode == LimitMode.Off -> muted
        status.state == "game" -> com.ktwo.freqcap.ui.AppSettings.accentForTheme()
        else -> Tok.Green
    }
    val bg = when {
        status == null -> mutedBg
        !status.alive -> Tok.Red.copy(alpha = 0.14f)
        status.paused || status.limitMode == LimitMode.Off -> mutedBg
        status.state == "game" -> com.ktwo.freqcap.ui.AppSettings.accentForTheme().copy(alpha = 0.14f)
        else -> Tok.Green.copy(alpha = 0.14f)
    }
    Tag(text = Fmt.badgeText(sample), fg = fg, bg = bg)
}


/** 直接显示核心状态，不重复探测或在 App 内重算场景。 */
@Composable
private fun ForegroundCard(vm: AppVm, sample: TelemetrySnapshot) {
    val status = sample.liveStatus
    val freshness = sample.freshness
    val apps by vm.apps.collectAsStateWithLifecycle()
    val pkg = status?.fg.orEmpty()
    val label = remember(apps, pkg) { apps.firstOrNull { it.pkg == pkg }?.label ?: pkg }
    SettingCard(
        title = "前台检测",
        icon = Icons.Search,
        trailing = { SmallButton("刷新") { vm.refreshStatus() } },
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            if (pkg.isNotEmpty()) {
                com.ktwo.freqcap.ui.AppIcon(pkg = pkg, label = label, size = 44.dp)
                Spacer(Modifier.width(12.dp))
            }
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = when {
                        pkg.isNotEmpty() -> label
                        freshness == Freshness.Stale -> "状态已过期"
                        sample.runtimeSample == RuntimeSample.Stopped -> "守护未运行"
                        sample.runtimeSample == RuntimeSample.Waiting -> "等待守护采样"
                        status == null -> "尚未读取有效状态"
                        status.screen == "off" -> "息屏 · 暂无前台包名"
                        else -> "未识别到唯一前台应用"
                    },
                    fontSize = 15.sp,
                    fontWeight = FontWeight.SemiBold,
                    color = MiuixTheme.colorScheme.onSurfaceContainer,
                )
                if (pkg.isNotEmpty() && label != pkg) {
                    Text(pkg, fontSize = 12.sp, color = MiuixTheme.colorScheme.onSurfaceContainerVariant)
                }
            }
        }
        Spacer(Modifier.height(12.dp))
        WeightedRow {
            DeviceCell("检测来源", Fmt.foregroundSourceText(status?.fgSource), Modifier.weight(1f))
            DeviceCell("核心场景", Fmt.sceneText(status?.scene), Modifier.weight(1f))
        }
        Spacer(Modifier.height(10.dp))
        CardDesc("屏幕：${Fmt.screenText(status?.screen)} · 使用模块报告的前台包名、来源和场景。")
    }
}
