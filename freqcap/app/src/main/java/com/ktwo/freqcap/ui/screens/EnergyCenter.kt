package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.data.*
import com.ktwo.freqcap.ui.*
import com.ktwo.freqcap.util.Fmt
import java.util.Locale
import kotlin.math.abs
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.MiuixTheme

private fun mhz(khz: Long): String = String.format(Locale.ROOT, "%.3f", khz / 1000.0)
    .trimEnd('0').trimEnd('.') + " MHz"
private fun watts(uw: Int) = String.format(Locale.ROOT, "%.3f W", uw / 1e6)
private val refLabels = listOf("省电", "均衡", "性能", "极速")

@Composable
internal fun EnergyCenter(vm: AppVm) {
    val prop by vm.prop.collectAsStateWithLifecycle()
    val saved by vm.orig.collectAsStateWithLifecycle()
    val draft by vm.conf.collectAsStateWithLifecycle()
    val sample by vm.telemetry.collectAsStateWithLifecycle()
    val clusters by vm.clusters.collectAsStateWithLifecycle()
    val plan by vm.energyPlan.collectAsStateWithLifecycle()
    val error by vm.energyError.collectAsStateWithLifecycle()
    val reading by vm.energyBusy.collectAsStateWithLifecycle()
    val saving by vm.saving.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val walt by vm.waltBusy.collectAsStateWithLifecycle()
    val target by vm.modeTarget.collectAsStateWithLifecycle()
    val code = prop.versionCode.toIntOrNull() ?: sample.status?.moduleVersionCode ?: 0
    val options = EnergyOptions.read(code, saved)
    val available = options.supported
    val idle = !reading && !saving && !busy && !walt && target == null
    val smart = LimitMode.fromWire(saved["LIMIT_MODE"]) == LimitMode.Advanced
    val validInterval = (saved["INTERVAL"]?.trim()?.toIntOrNull() ?: 0) in 1..5
    val live = sample.liveStatus?.takeIf { it.moduleVersionCode == code && !it.paused }
    val current = live?.energy
    var confirm by remember(code, saved[EM_KEY], smart) { mutableStateOf("") }
    LaunchedEffect(code, available) { if (available) vm.readEnergy() }

    if (!available) {
        SettingCard(title = "能效中心", icon = Icons.Bolt) {
            CardDesc(when {
                code == 0 -> "暂未确认当前模块版本。"
                code < 1412 -> "当前模块 $code 没有能效接口。升级模块到 1413 并重启后，可在这里查看曲线和设置策略。"
                else -> "当前模块未返回能效配置，请刷新后再试。"
            })
            ColGap(10)
            HintText("升级 App 不会自动安装、启用或切换模块。原有限频功能仍可使用。")
            ColGap(12)
            SecondaryBtn("重新读取配置", Modifier.fillMaxWidth(), enabled = idle) { vm.loadConfigPage() }
        }
        return
    }
    fun permit(key: String, value: String) = idle && energyWritePermitted(code, saved, key, value, plan, clusters)
    var feedback by remember(code, saved[EM_KEY], smart, saved["INTERVAL"], plan) { mutableStateOf<String?>(null) }
    fun pick(mode: EnergyMode, confirmed: Boolean = false) {
        val why = if (!idle) "正在读取或保存，请稍后再试。" else
            energyBlockReason(code, saved, EM_KEY, mode.wire, plan, clusters)
        feedback = why
        if (why != null) { vm.toast(why); return }
        if (!confirmed && mode in setOf(EnergyMode.Apply, EnergyMode.Compat, EnergyMode.Auto)) confirm = mode.wire
        else vm.setEnergy(EM_KEY, mode.wire)
    }
    SettingCard(title = "能效策略", icon = Icons.Bolt) {
        val chosen = options.mode
        CardDesc(when (chosen) {
            EnergyMode.Apply -> "轻载稳定时，在原有智能上限内最多再降一个频点。"
            EnergyMode.Observe -> "只比较可用频点，不额外降频。需要自动生效时，请选「观察后自动应用」。"
            EnergyMode.Auto -> "各簇独立观察。同一前台连续 3 次建议同一频点，才自动降一档；条件变化后重新观察。"
            EnergyMode.Compat -> "按本机频率表保守调节无模型的簇，不使用估算功耗；有模型的簇沿用原智能上限。"
            else -> "不额外调整频率，仍可查看本机的内核能量表。"
        })
        ColGap(12)
        Column(Modifier.fillMaxWidth().selectableGroup(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf(EnergyMode.Off, EnergyMode.Observe, EnergyMode.Apply).forEach { item ->
                    EnergyChoice(item.label, item == chosen, true, Modifier.weight(1f)) { pick(item) }
                }
            }
            if (code >= 1415) {
                EnergyChoice(EnergyMode.Auto.label, chosen == EnergyMode.Auto, true, Modifier.fillMaxWidth()) {
                    pick(EnergyMode.Auto)
                }
            } else HintText("观察后自动应用需要模块 1415 或更新版。")
            if (chosen == EnergyMode.Compat || (code >= 1414 && plan?.let { it.ready < it.policies.size } == true)) {
                EnergyChoice("兼容应用 · 仅无模型簇", chosen == EnergyMode.Compat, true, Modifier.fillMaxWidth()) {
                    pick(EnergyMode.Compat)
                }
            }
        }
        ColGap(8)
        val why = if (!reading && smart && validInterval && plan?.ready == 0 && chosen != EnergyMode.Compat && chosen != EnergyMode.Auto)
            energyBlockReason(code, saved, EM_KEY, "apply", plan, clusters) else null
        (feedback ?: why)?.let { CardDesc(it) }
        if (chosen == EnergyMode.Auto) {
            HintText("按簇优先使用原生模型，无表簇使用已校验的常规频点。无需开启整机对照。")
        } else if (code >= 1414 && plan?.compatCount(clusters)?.let { it > 0 } == true)
            HintText("兼容应用不依赖观察。仅在稳定轻载时降一个真实频点，降幅不超过 10%。")
        HintText("选项单独保存，不提交其他页面的草稿。关闭只停用能效扩展。")
        if (!smart) {
            ColGap(12)
            CardDesc("当前为「${Fmt.modeText(LimitMode.fromWire(saved["LIMIT_MODE"]))}」，切换到智能模式后才能开启。")
            SecondaryBtn("切换到智能模式", Modifier.fillMaxWidth(), enabled = idle) { confirm = "smart" }
        } else if (!validInterval) {
            ColGap(10)
            CardDesc("请先在「全局配置」将守护检查间隔设为 1–5 秒并保存。")
        }
        if (draft["INTERVAL"] != saved["INTERVAL"]) HintText("检查间隔有未保存的修改，此处使用已保存值。")
        if (reading) CardDesc(if (saving) "正在保存并回读…" else "正在读取本机能量表…")
        error?.let { ColGap(8); CardDesc(it) }
    }
    ConfirmDialog(
        show = confirm.isNotBlank(),
        text = when (confirm) {
            "smart" -> "切换到智能模式？这会保存模式并可能启动守护。已保存的智能设置将生效。"
            "auto" -> "先观察，再按簇自动降一档？同一前台的同一候选连续出现 3 次后才应用。有模型用原生建议，无模型用本机频率表（降幅不超过 10%）。充电、负载升高或进入游戏时撤销额外降档。"
            "compat" -> "允许使用本机常规频率表？只有缺少原生模型的簇才会在持续轻载时最多降一档（≤10%）。不会用整机功耗推算 CPU 能耗，也不会改动最低频。"
            else -> "仅对有原生能量表的簇，允许在合适时降低一个频点？游戏和豁免应用仍交还系统。"
        },
        confirmText = if (confirm == "smart") "切换" else "允许应用",
        onConfirm = {
            val op = confirm
            confirm = ""
            if (op == "smart") {
                if (idle) vm.applyLimitMode(LimitMode.Advanced) else vm.toast("正在处理其他设置，请重试")
            } else EnergyMode.parse(op)?.let { pick(it, confirmed = true) }
        },
        onDismiss = { confirm = "" },
    )
    SettingCard(title = "守护读数", icon = Icons.Chip) {
        KeyValueRow("已保存", options.mode?.label ?: "—")
        if (current == null) {
            CardDesc(when {
                sample.freshness == Freshness.Stale -> "样本已过期，旧读数已隐藏。"
                sample.runtimeSample == RuntimeSample.Stopped -> "守护未运行，暂时没有实时数据。"
                sample.liveStatus?.paused == true -> "守护已暂停。"
                !smart -> "当前不是智能模式。"
                else -> "等待智能模式的有效采样。"
            })
        } else {
            KeyValueRow("运行中", current.mode.label)
            if (current.mode != options.mode) HintText("已保存的设置与运行值不同，等待守护下次采样。")
            if (current.mode != EnergyMode.Off) {
                KeyValueRow("原生模型", "${current.ready} 簇")
                if (current.mode != EnergyMode.Compat)
                    KeyValueRow("原生决策", "候选 ${current.candidates} · 选中 ${current.selected}")
                if (current.compatReady > 0 || current.mode == EnergyMode.Compat) {
                    KeyValueRow("兼容频表", "${current.compatReady} 簇")
                    KeyValueRow("兼容决策", "候选 ${current.compatCandidates} · 选中 ${current.compatSelected}")
                }
                if (current.mode == EnergyMode.Auto && current.mode == options.mode) {
                    KeyValueRow("连续相同建议", "${current.autoStreak} / 3")
                    KeyValueRow("节点已确认", "${current.autoApplied} 簇")
                    HintText("各簇单独计数，进度显示最快的一簇。无需保持 App 在前台。")
                }
                if (current.mode == options.mode) CardDesc(current.decisionText())
                HintText("选中是策略目标，实际是否生效请对照下方节点上限。")
            }
        }
    }
    SettingCard(title = "分簇能量表", trailing = {
        SmallButton(if (reading) "读取中" else "刷新", enabled = idle) { vm.readEnergy() }
    }) {
        val view = plan
        when {
            view == null -> CardDesc(if (reading) "正在核对频点…" else "没有可显示的能量表。请刷新重试。")
            view.policies.isEmpty() -> CardDesc("没有检测到可读取的 CPU 簇。")
            else -> {
                CardDesc("预览可用 ${view.ready} / ${view.policies.size} 簇 · 与守护实际加载状态分开显示")
                if (view.ready < view.policies.size) HintText(when {
                    code < 1414 -> "观察不会补齐缺失的模型。兼容应用需升级模块至 1414 并重启。"
                    view.compatCount(clusters) > 0 -> "可用兼容频表 ${view.compatCount(clusters)} 簇。仅显示真实频率，不虚构功率曲线。"
                    else -> "无表簇没有校验通过且步长合适的频点；原智能模式仍可使用。"
                })
                ColGap(12)
                var pol by remember(view) { mutableStateOf((view.policies.firstOrNull { it.ready } ?: view.policies.first()).policy) }
                Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).selectableGroup(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    view.policies.forEach { c ->
                        EnergyChoice(c.policy, c.policy == pol, true, Modifier.widthIn(min = 90.dp)) { pol = c.policy }
                    }
                }
                val domain = view.policies.firstOrNull { it.policy == pol } ?: view.policies.first()
                val cluster = clusters?.cpu?.firstOrNull { it.pol == domain.policy }
                val cpu = live?.cpu?.firstOrNull { it.pol == domain.policy }
                ColGap(12)
                cluster?.cpus?.takeIf { it.isNotBlank() }?.let { CardDesc("CPU $it") }
                if (domain.ready) {
                    CardDesc("${domain.source?.label} · ${domain.eligible.size} / ${domain.points.size} 个常规点可选")
                    EnergyCurve(domain)
                } else {
                    CardDesc(domain.problem ?: "该簇没有可用数据。")
                    view.compatKhz[domain.policy]?.takeIf { f -> f == cluster?.freqs?.sorted() && f.last() == cluster?.maxKhz }?.let { f ->
                        KeyValueRow("常规频点", "${f.size} 档")
                        CardDesc("${mhz(f.first())} 至 ${mhz(f.last())} · 非功率模型")
                    }
                }
                if (cpu != null) {
                    KeyValueRow("守护目标", cpu.targetKhz.takeIf { it > 0 }?.let(::mhz) ?: "—")
                    KeyValueRow("节点上限", cpu.maxKhz.takeIf { it > 0 }?.let(::mhz) ?: "—")
                    HintText(Fmt.cpuCapText(cpu.capState))
                }
            }
        }
    }
    if (options.passive != null) {
        SettingCard(title = "被动观测") {
            val next = if (options.passive) "0" else "1"
            SwitchField("无表簇整机对照", options.passive,
                summary = "对照同一前台的四个自然驻留窗口，不主动跑分、不参与调频。",
                enabled = permit(PASSIVE_KEY, next)) { vm.setEnergy(PASSIVE_KEY, if (it) "1" else "0") }
            val passive = current?.takeIf { it.mode == options.mode }?.passive
            CardDesc(when {
                options.mode == EnergyMode.Off -> "请先选择「观察」，关闭策略时不采集。"
                plan?.let { it.policies.isNotEmpty() && it.ready == it.policies.size } == true -> "预览中所有簇都有模型，无需额外采集。"
                !options.passive -> energyBlockReason(code, saved, PASSIVE_KEY, "1", plan, clusters)
                    ?: "如需整机功率读数，请开启上方开关。此项不会解锁或改变调频策略。"
                passive == null -> current?.decisionText() ?: "守护未返回可用观测，先核对上方运行状态。"
                passive.state == "guard" && current.reason != null && current.reason !in setOf("no_model", "no_step", "selected", "observe", "blocked") -> current.decisionText()
                else -> passiveLabel(passive.state)
            })
            if (options.passive && current != null && passive != null) {
                if (passive.windows > 0) KeyValueRow("有效窗口", "${passive.windows} / 4")
                if (current.elapsedSec != null && current.sampleCount != null)
                    KeyValueRow("本窗进度", "${current.elapsedSec} 秒 · ${current.sampleCount} 个样本")
                passive.systemUw?.let { KeyValueRow("本组整机均值", watts(it)) }
                val age = current.recentAgeSec?.let { it + ((sample.ageMs ?: 0L) + 999L) / 1000L }
                if (passive.systemUw == null && current.recentUw != null && age != null && age in 0L..300L) {
                    KeyValueRow("上次合格窗口", watts(current.recentUw))
                    HintText("历史整机均值 · ${age} 秒前，可能来自其他前台，不参与限频和本轮配对。")
                }
                passive.pair?.let { pair ->
                    val table = clusters?.cpu?.firstOrNull { it.pol == "policy${pair.policy}" }?.freqs?.sorted()
                    val index = table?.indexOf(pair.lowKhz.toLong()) ?: -1
                    if (index >= 0 && table?.getOrNull(index+1) == pair.highKhz.toLong()) {
                        FieldLabel("policy${pair.policy} · 整机窗口均值")
                        KeyValueRow("低频窗口", "${mhz(pair.lowKhz.toLong())} · ${watts(pair.lowUw)}")
                        KeyValueRow("高频窗口", "${mhz(pair.highKhz.toLong())} · ${watts(pair.highUw)}")
                    } else HintText("当前簇与对照记录不一致，已隐藏配对数据。")
                }
                HintText("每窗至少 60 秒。整机估算包含屏幕和后台活动，不能视作 CPU 功耗或省电比例。")
            }
        }
    } else if (code == 1412) {
        SettingCard(title = "被动观测") { CardDesc("模块 1413 起支持无表簇整机对照。") }
    }
}

private fun passiveLabel(state: String) = when (state) {
    "warming" -> "正在建立驻留基线。"
    "collecting" -> "正在积累对照窗口。"
    "guard" -> "需亮屏、放电、电量至少 10%，且在同一前台保持低负载。"
    "table" -> "常规频率表不完整，不能做整机对照。继续等待也不会生成频表。"
    "meter" -> "电量计数据不足或精度不够。"
    "residency" -> "频率驻留统计缺失或波动过大。"
    "panel" -> "未能确认单一活跃背光。"
    "boundary", "drift", "expired" -> "环境变化或样本到期，重新采集。"
    "paired" -> "已匹配两组相邻频点的整机样本。"
    "unmatched" -> "四个窗口未能匹配，不推断功耗差异。"
    "model" -> "守护已加载各簇模型。"
    else -> "未采集，等待守护更新。"
}

@Composable
private fun EnergyChoice(text: String, active: Boolean, enabled: Boolean, modifier: Modifier, onPick: () -> Unit) {
    val accent = AppSettings.accentForTheme()
    val scheme = MiuixTheme.colorScheme
    val shape = RoundedCornerShape(15.dp)
    Box(modifier.clip(shape)
        .background(if (active) accent.copy(alpha = .13f) else scheme.surfaceContainerHigh)
        .border(1.dp, if (active) accent else Color.Transparent, shape)
        .selectable(selected = active, enabled = enabled || active, role = Role.RadioButton, onClick = { if (enabled) onPick() })
        .heightIn(min = 48.dp).padding(horizontal = 7.dp, vertical = 6.dp),
        contentAlignment = Alignment.Center) {
        Text(text, fontSize = 14.sp, fontWeight = if (active) FontWeight.Bold else FontWeight.Normal,
            color = scheme.onSurfaceContainer.copy(alpha = if (enabled || active) 1f else .47f))
    }
}

@Composable
private fun EnergyCurve(domain: EnergyCluster) {
    val points = domain.eligible
    val refs = domain.references
    val top = points.last()
    var index by remember(domain) { mutableIntStateOf(points.indexOfFirst { it.khz == refs[1] }.coerceAtLeast(0)) }
    val point = points[index.coerceIn(points.indices)]
    var tier by remember(domain) { mutableIntStateOf(1) }
    fun select(i: Int) {
        index = i.coerceIn(points.indices)
        tier = refs.indexOf(points[index].khz)
    }
    val accent = AppSettings.accentForTheme()
    val grid = MiuixTheme.colorScheme.onSurfaceContainerVariant.copy(alpha = .14f)
    val ink = MiuixTheme.colorScheme.onSurfaceContainer
    val surface = MiuixTheme.colorScheme.surfaceContainer
    ColGap(15)
    Text(mhz(point.khz), fontSize = 25.sp, color = ink, fontWeight = FontWeight.SemiBold)
    CardDesc(String.format(Locale.ROOT, "单核模型 %.3f mW · 容量 %d · 成本 %d", point.uw/1000.0, point.capacity, point.cost))
    ColGap(14)
    HintText("单核模型功率 ↑")
    Canvas(Modifier.fillMaxWidth().height(166.dp)
        .semantics { contentDescription = "模型曲线，第 ${index+1} / ${points.size} 点，${mhz(point.khz)}，可用下方按钮切换" }
        .pointerInput(domain) {
            detectTapGestures { pos ->
                val pad = 10.dp.toPx()
                val x = ((pos.x-pad)/(size.width-2*pad).coerceAtLeast(1f)).coerceIn(0f,1f)
                select(points.indices.minBy { abs(points[it].capacity - x * top.capacity) })
            }
        }) {
        val pad = 10.dp.toPx()
        val w = size.width - 2*pad
        val h = size.height - 2*pad
        fun at(p: EnergyPoint) = Offset(pad + w * p.capacity.toFloat()/top.capacity.toFloat(),
            pad + h * (1f - p.uw.toFloat()/top.uw.toFloat()))
        for (i in 0..4) {
            val dx = pad + i*w/4
            val dy = pad + i*h/4
            drawLine(grid, Offset(pad,dy), Offset(pad+w,dy), 1.dp.toPx())
            drawLine(grid, Offset(dx,pad), Offset(dx,pad+h), 1.dp.toPx())
        }
        val path = Path()
        points.forEachIndexed { i, p ->
            val o = at(p)
            if (i == 0) path.moveTo(o.x,o.y) else path.lineTo(o.x,o.y)
        }
        drawPath(path,accent,style = Stroke(width = 2.4.dp.toPx(), cap = StrokeCap.Round))
        points.forEach { p ->
            val o = at(p)
            drawCircle(accent, if (p.khz in refs) 4.dp.toPx() else 2.dp.toPx(),o)
            if (p.khz in refs) drawCircle(surface,2.dp.toPx(),o)
        }
        val o = at(point)
        drawLine(accent.copy(alpha = .5f), o,Offset(o.x,pad+h),1.dp.toPx())
        drawCircle(accent.copy(alpha = .23f),10.dp.toPx(),o)
        drawCircle(surface,6.dp.toPx(),o)
        drawCircle(ink,4.dp.toPx(),o)
    }
    Row(Modifier.fillMaxWidth(),horizontalArrangement = Arrangement.SpaceBetween) {
        HintText("0")
        HintText("相对容量 → 100%")
    }
    ColGap(8)
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        SecondaryBtn("上一点",Modifier.weight(1f),index>0) { select(index-1) }
        FieldLabel("${index+1} / ${points.size}")
        SecondaryBtn("下一点",Modifier.weight(1f),index<points.lastIndex) { select(index+1) }
    }
    ColGap(14)
    FieldLabel("四档参考点")
    ColGap(6)
    Column(Modifier.selectableGroup()) {
        for (i in 0..3) {
            val selected = i == tier
            Row(Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp))
                .background(if (selected) accent.copy(alpha=.13f) else Color.Transparent)
                .selectable(selected = selected, role = Role.RadioButton, onClick = {
                    index = points.indexOfFirst { it.khz == refs[i] }.coerceAtLeast(0)
                    tier = i
                }).heightIn(min=48.dp).padding(vertical=7.dp,horizontal=12.dp),
                verticalAlignment = Alignment.CenterVertically) {
                FieldLabel(refLabels[i],Modifier.weight(1f))
                Text(mhz(refs[i]),color=ink,fontSize=14.sp,fontWeight=if(selected) FontWeight.Bold else FontWeight.Normal)
            }
        }
    }
    ColGap(8)
    HintText("选择参考点只移动光标，不写入频率。曲线来自内核模型，不是实际耗电。")
}
