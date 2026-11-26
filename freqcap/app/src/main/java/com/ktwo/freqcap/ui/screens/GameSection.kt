package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Row
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.CollapsibleHeader
import com.ktwo.freqcap.ui.DirtyChip
import com.ktwo.freqcap.ui.EmptyState
import com.ktwo.freqcap.ui.FieldLabel
import com.ktwo.freqcap.ui.HintText
import com.ktwo.freqcap.ui.InputField
import com.ktwo.freqcap.ui.NumberField
import com.ktwo.freqcap.ui.PrimaryBtn
import com.ktwo.freqcap.ui.SectionTitle
import com.ktwo.freqcap.ui.SegRow
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SmallButton
import com.ktwo.freqcap.ui.SwitchField
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.MiuixTheme

/**
 * 游戏配置整块（§3.4）：接管方式 → FAS 帧感知 → 系统接管说明 → 风驰辅助调速器。
 * 被 ConfigScreen 的「游戏配置」子页内嵌调用。
 */

private const val TAKEOVER_AUTO = "auto"
private const val TAKEOVER_SYSTEM = "system"
private const val TAKEOVER_FAS = "fas"

private val TakeoverLabels = listOf("自动", "系统", "FAS")

/** 配置值 → 分段选中项（`system` / `fengchi` 都算「系统」，未知值算「自动」）。 */
private fun takeoverIndex(raw: String): Int = when (raw.trim().lowercase()) {
    "fas" -> 2
    "system", "fengchi" -> 1
    else -> 0
}

private fun takeoverKey(index: Int): String = when (index) {
    1 -> TAKEOVER_SYSTEM
    2 -> TAKEOVER_FAS
    else -> TAKEOVER_AUTO
}

private fun takeoverDesc(index: Int): String = when (index) {
    1 -> "纯系统接管：解锁频率并交还系统/厂商调度，不启用 FAS，也不强制写厂商节点。"
    2 -> "纯 FAS 接管：按帧时间调频，并压制厂商 CPU 频率上限。"
    else -> "检测到系统具备厂商调度接管能力时交给系统；没有时自动改用 FAS。"
}

/** 原样读取配置值（保留空串，便于输入框清空后重新输入）。 */
private fun Map<String, String>.gameRaw(key: String, def: String = ""): String = this[key] ?: def

@Composable
fun GameSection(vm: AppVm) {
    val conf by vm.conf.collectAsStateWithLifecycle()
    val fengchiAvail by vm.fengchiAvailable.collectAsStateWithLifecycle()
    // 在这里读一次：分组 / 编辑值变化都会让整块重组，未保存计数才能跟着刷新。
    val groups by vm.fengchiGroups.collectAsStateWithLifecycle()
    val edits by vm.fengchiEdits.collectAsStateWithLifecycle()

    var fasExpanded by remember { mutableStateOf(false) }
    var fengchiExpanded by remember { mutableStateOf(false) }

    val takeoverIdx = takeoverIndex(conf.gameRaw("GAME_TAKEOVER", TAKEOVER_AUTO))
    val isAuto = takeoverIdx == 0
    val isSystem = takeoverIdx == 1
    val isFas = takeoverIdx == 2

    // ── 游戏接管方式 ─────────────────────────────────────────────────────
    SectionTitle("游戏接管方式")
    SettingCard {
        SegRow(options = TakeoverLabels, selected = takeoverIdx) { idx ->
            vm.setConf("GAME_TAKEOVER", takeoverKey(idx))
            // 选「FAS」必须同时打开本模块的 FAS 闭环；选「系统」关掉，
            // 否则引擎仍会进 kGameFas，按 FAS_GAME_CAP_PCT 压制游戏。
            when (idx) {
                1 -> vm.setConf("FAS_CONTROL_ENABLED", "0")
                2 -> vm.setConf("FAS_CONTROL_ENABLED", "1")
            }
        }
        ColGap(14)
        CardDesc(takeoverDesc(takeoverIdx))
        ColGap(8)
        HintText("三种模式互斥，同一时间只会启用一种接管方式。")
        if (isAuto || isFas) {
            ColGap(4)
            HintText("FAS 若 10 秒内取不到帧数据，会自动回退系统接管。")
        }
    }

    // ── FAS 帧感知（自动 / FAS 时出现） ─────────────────────────────────
    if (isAuto || isFas) {
        SettingCard {
            CollapsibleHeader(
                title = "FAS 帧感知",
                expanded = fasExpanded,
                onToggle = { fasExpanded = !fasExpanded },
            )
            val fasOn = conf.gameRaw("FAS_CONTROL_ENABLED", "0").trim() == "1"
            ColGap(10)
            SwitchField(
                label = "启用 FAS 闭环",
                checked = fasOn,
                summary = "关闭时只启动外部 fas-rs，不启用本模块的帧时间闭环",
            ) { vm.setConf("FAS_CONTROL_ENABLED", if (it) "1" else "0") }
            if (fasOn && conf.gameRaw("FAS_DRY_RUN", "1").trim() == "1") {
                ColGap(6)
                HintText("FAS_DRY_RUN=1：只算不下发，FAS 不会真正调频；请在 WebUI 关闭 dry-run。")
            }
            if (fasExpanded) {
                ColGap(12)
                NumberField(
                    label = "目标帧率",
                    value = conf.gameRaw("FAS_TARGET_FPS", "120"),
                    unit = "fps",
                    summary = "游戏名单内所有游戏的默认目标帧率",
                ) { vm.setConf("FAS_TARGET_FPS", it) }

                NumberField(
                    label = "掉帧裕量",
                    value = conf.gameRaw("FAS_MARGIN_FPS", "1"),
                    unit = "fps",
                    summary = "允许的目标以下波动，越小越激进",
                ) { vm.setConf("FAS_MARGIN_FPS", it) }

                NumberField(
                    label = "温控阈值",
                    value = conf.gameRaw("FAS_TEMP_C", "88"),
                    unit = "℃",
                    summary = "核心温度超过后逐步降低目标帧率",
                ) { vm.setConf("FAS_TEMP_C", it) }

                // FAS_MODE 目前没有引擎映射（写入后无人读取），先不展示，
                // 避免用户以为切换档位会改变策略。

            }
        }
    }

    // ── 系统接管说明（仅「系统」） ───────────────────────────────────────
    if (isSystem) {
        SettingCard(title = "系统接管说明") {
            CardDesc("解锁 CPU/GPU 上限，把节点权限交给系统厂商调度；游戏退出后按宽限时间恢复日用限制。")
        }
    }

    // ── 风驰辅助调速器（系统 / 自动 且 风驰可用） ───────────────────────
    val hasFengchi = fengchiAvail?.available == true
    if ((isSystem || isAuto) && hasFengchi) {
        SectionTitle("风驰辅助调速器")
        SettingCard {
            CollapsibleHeader(
                title = "hmbird / scx 参数",
                expanded = fengchiExpanded,
                onToggle = { fengchiExpanded = !fengchiExpanded },
                extra = {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        DirtyChip(vm.fengchiDirtyCount)
                        SmallButton("刷新") { vm.reloadFengchi() }
                    }
                },
            )
            if (fengchiExpanded) {
                ColGap(12)
                CardDesc(
                    "参数取自「辅助调速器」脚本：hmbird/scx 的 target_loads、阈值、步进、采样与软频限制，" +
                        "以及 LLCC 最大频率。hmbird 节点需要风驰激活后才出现。"
                )
                ColGap(12)
                if (groups.isEmpty()) {
                    EmptyState(listOf("未发现可调参数。进入一局游戏让风驰接管后点刷新。"))
                } else {
                    for (g in groups) {
                        ColGap(4)
                        Text(
                            text = g.label,
                            fontSize = 11.sp,
                            fontWeight = FontWeight.SemiBold,
                            letterSpacing = 0.9.sp,
                            color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                        )
                        ColGap(6)
                        if (g.pending) {
                            HintText(
                                "风驰当前未激活：显示参考默认值或已保存值。进入系统接管游戏后，" +
                                    "未保存项会自动写入参考默认值，已保存项优先。"
                            )
                            ColGap(8)
                        }
                        for (p in g.params) {
                            InputField(
                                label = p.label,
                                value = edits[p.id] ?: p.value,
                                summary = p.desc.takeIf { it.isNotEmpty() },
                            ) { vm.setFengchiParam(p.id, it) }
                        }
                    }
                    ColGap(4)
                    PrimaryBtn(
                        text = "保存风驰参数",
                        enabled = vm.fengchiDirtyCount > 0,
                    ) { vm.saveFengchiEdits() }
                }
            }
        }
    }
}
