package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.data.CpuCluster
import com.ktwo.freqcap.data.GpuConfig
import com.ktwo.freqcap.data.LimitMode
import com.ktwo.freqcap.data.SceneCapConfig
import com.ktwo.freqcap.ui.*
import com.ktwo.freqcap.util.Fmt

@Composable
fun ConfigScreen(vm: AppVm) {
    var subTab by remember { mutableIntStateOf(0) }
    val loading by vm.configLoading.collectAsStateWithLifecycle()
    val orig by vm.orig.collectAsStateWithLifecycle()

    ScreenColumn(vm) {
        SegRow(listOf("全局配置", "日用配置", "能效中心"), subTab) { subTab = it }
        ColGap(14)
        when {
            loading -> EmptyState(listOf("加载配置中…"))
            orig.isEmpty() -> SettingCard {
                HintText("无法读取限频配置")
                SmallButton("重试") { vm.loadConfigPage() }
            }
            subTab == 2 -> EnergyCenter(vm)
            else -> {
                if (subTab == 0) GlobalSection(vm) else DailySection(vm)
                OpsCard(vm)
                BackupCard(vm)
            }
        }
    }
}

@Composable
private fun GlobalSection(vm: AppVm) {
    val conf by vm.conf.collectAsStateWithLifecycle()
    val orig by vm.orig.collectAsStateWithLifecycle()
    val telemetry by vm.telemetry.collectAsStateWithLifecycle()
    val status = telemetry.status
    val freshness = telemetry.freshness
    val waltBusy by vm.waltBusy.collectAsStateWithLifecycle()
    val modeTarget by vm.modeTarget.collectAsStateWithLifecycle()
    val saving by vm.saving.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val saved = orig["WALT_CAP_ENABLED"]?.trim()

    if (status?.waltSupported == true) {
        SectionTitle("WALT 上限")
        SettingCard {
            if (saved == "0" || saved == "1") {
                SwitchField(
                    label = "同步 WALT 频率上限",
                    checked = saved == "1",
                    enabled = status?.canConfigureWalt == true && !waltBusy && modeTarget == null && !saving && !busy,
                    summary = "同步守护已确认的 CPU 上限，不切换调速器。修改立即保存，无需重启。",
                ) { vm.setWaltEnabled(it) }
            }
            val actual = when (telemetry.runtimeSample) {
                com.ktwo.freqcap.data.RuntimeSample.Stopped -> "守护未运行"
                com.ktwo.freqcap.data.RuntimeSample.Waiting -> "等待守护采样"
                else -> Fmt.waltText(status, freshness)
            }
            CardDesc("当前状态：$actual")
            Fmt.waltReasonText(status, freshness)?.let { HintText(it) }
            if (waltBusy) HintText("正在保存…")
        }
    }

    if (LimitMode.fromWire(orig["LIMIT_MODE"]) == LimitMode.Advanced && "SMART_LEARN" in conf) {
        SectionTitle("智能模式")
        SettingCard {
            SwitchField(
                label = "时段学习",
                checked = conf["SMART_LEARN"]?.trim() != "0",
                enabled = modeTarget == null && !saving && !busy,
                summary = "按工作日、周末与时段学习。关闭时保留旧记录但不使用，负载与温度决策仍生效；修改后点保存。",
            ) { vm.setConf("SMART_LEARN", if (it) "1" else "0") }
        }
    }

    if ("INTERVAL" in conf) {
        SectionTitle("守护进程")
        SettingCard {
            NumberField(
                label = "守护检查间隔",
                value = conf["INTERVAL"].orEmpty().trim(),
                unit = "秒",
                summary = "检查前台、场景及 CPU/GPU 上限的间隔（1–60 秒）。"
            ) { vm.setConf("INTERVAL", it) }
        }
    }
}

@Composable
private fun DailySection(vm: AppVm) {
    val conf by vm.conf.collectAsStateWithLifecycle()
    val orig by vm.orig.collectAsStateWithLifecycle()
    val clusters by vm.clusters.collectAsStateWithLifecycle()
    val mode = LimitMode.fromWire(orig["LIMIT_MODE"])
    val cpus = clusters?.cpu.orEmpty()
    val keys = cpus.map { it.key }.filter { it in CpuKeys }.toSet().ifEmpty { CpuKeys.toSet() }

    SectionTitle("各簇 CPU 频率上限")
    SettingCard {
        CardDesc("按各簇最高频率的百分比设上限，不锁定实际频率。预估档位不代表实时生效值。")
        if (mode == LimitMode.Off) HintText("当前关闭限频；这里可以预先保存 CPU 配置。")
        if (cpus.isEmpty()) HintText("暂未检测到 CPU 簇，下面显示通用配置项。")
        ColGap(12)
        for (key in CpuKeys.filter { it in keys }) {
            val confKey = Fmt.clusterConfKey(key)
            val policies = cpus.filter { it.key == key }
            val pct = conf.pct(confKey, CpuDefaults.getValue(key), 1..100)
            PctSliderField(
                label = Fmt.clusterLabel(key),
                value = pct,
                range = 1..100,
                hint = estimate(policies, conf, 100),
            ) { vm.setConf(confKey, it.toString()) }
        }
    }

    clusters?.gpu?.takeIf { it.supported }?.let { gpu ->
        val options = GpuConfig.fromConf(conf)
        val saving by vm.saving.collectAsStateWithLifecycle()
        val busy by vm.busy.collectAsStateWithLifecycle()
        val modeTarget by vm.modeTarget.collectAsStateWithLifecycle()
        SectionTitle("GPU 频率上限")
        SettingCard {
            SwitchField(
                label = "启用 GPU 上限",
                checked = options.enabled,
                enabled = !saving && !busy && modeTarget == null,
                summary = "这是所有场景的 GPU 总开关。普通应用使用下方百分比，分类应用可单独选档。",
            ) { vm.setConf(GpuConfig.ENABLED_KEY, if (it) "1" else "0") }
            if (mode == LimitMode.Off) HintText("当前关闭限频；可预先保存设置。")
            if (options.enabled) {
                val estimate = gpu.previewCapHz(options.pct)
                PctSliderField(
                    label = "最高频率百分比",
                    value = options.pct,
                    range = GpuConfig.PCT_RANGE,
                    hint = when {
                        options.pct == 100 -> "100%：不额外限制 GPU。"
                        estimate == null -> "低于可用频点，不施加上限。"
                        else -> "按频点向下对齐：${Fmt.freqTextHz(estimate)}；触及当前最低频则不施加。"
                    },
                ) { if (!saving && !busy && modeTarget == null) vm.setConf(GpuConfig.PCT_KEY, it.toString()) }
            }
        }
    }

    SectionTitle("场景频率上限")
    val sceneEnabled = conf["SCENE_ENABLED"] == "1"
    val compatible = SceneCapConfig.SCENES.all { "SCENE_${it}_CAP" in orig }
    val saving by vm.saving.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val modeTarget by vm.modeTarget.collectAsStateWithLifecycle()
    val editing = !saving && !busy && modeTarget == null
    SettingCard {
        SwitchField(
            label = "启用场景限频",
            checked = sceneEnabled,
            enabled = editing,
            summary = "在「应用」中分配场景。手选频点独立生效，不再乘全局或预设比例。",
        ) { vm.setConf("SCENE_ENABLED", if (it) "1" else "0") }
        when {
            !compatible -> HintText("当前模块未提供场景频点接口。请先更新配套模块并重启，原配置保持不变。")
            mode == LimitMode.Off || !sceneEnabled -> HintText("场景限频当前未生效，可以先选档并保存。")
            else -> HintText("百分比按硬件最高频计算。100% 交还系统，不锁满频；实际频率仍受负载、最低频和温控影响。")
        }
        if (compatible) {
            if (cpus.isEmpty()) HintText("未读到 CPU 频表，暂不能选 CPU 档位。")
            if (clusters?.gpu?.supported != true) HintText("未检测到支持的 GPU 后端。")
            else if (!GpuConfig.fromConf(conf).enabled) HintText("GPU 总开关已关闭，选档只保存、不生效。")
        }
    }
    if (compatible) {
        var expanded by remember { mutableStateOf<String?>(null) }
        for ((id, label) in SceneNames) {
            val capKey = "SCENE_${id}_CAP"
            val values = SceneCapConfig.parse(conf[capKey])
            val active = expanded == id
            val gpu = clusters?.gpu?.takeIf { it.supported }
            val fields = remember(conf, clusters, id) {
                sceneFields(id, conf, cpus, gpu?.frequenciesHz.orEmpty(), values)
            }
            SettingCard(title = label, trailing = {
                SmallButton(if (active) "收起" else "选频率", enabled = editing) {
                    expanded = if (active) null else id
                }
            }) {
                if (fields.isEmpty()) HintText("暂无可用频表，请重新读取配置。")
                if (!active) {
                    for (field in fields) CardDesc("${field.label}：${field.summary}")
                } else {
                    for (field in fields) {
                        androidx.compose.runtime.key(id, field.column) {
                            ScenePicker(field, values[field.column], editing) { selected ->
                                val next = SceneCapConfig.parse(vm.conf.value[capKey]).toMutableList()
                                next[field.column] = selected
                                vm.setConf(capKey, next.joinToString(","))
                            }
                        }
                    }
                    if (values.any { it > 0L } || conf[capKey] != SceneCapConfig.AUTO) {
                        SecondaryBtn("本场景全部恢复自动", modifier = Modifier.fillMaxWidth(), enabled = editing) {
                            vm.setConf(capKey, SceneCapConfig.AUTO)
                        }
                    }
                    HintText("自动沿用已有场景策略。修改后点下方「保存」。")
                }
            }
        }
    }
}

private val CpuKeys = SceneCapConfig.CPU_KEYS
private val CpuDefaults = mapOf("big" to 44, "mid2" to 50, "mid" to 48, "little" to 60)
private val SceneNames = listOf(
    "MEDIA" to "视频", "MUSIC" to "音乐", "SOCIAL" to "社交通讯", "READING" to "阅读",
    "NAV" to "导航", "CAMERA" to "相机", "STATIC" to "息屏",
)

private data class SceneField(
    val label: String, val column: Int, val frequencies: List<Long>,
    val top: Long, val preset: String, val summary: String,
)

private fun sceneFields(
    scene: String, conf: Map<String, String>, cpus: List<CpuCluster>,
    gpu: List<Long>, values: List<Long>,
): List<SceneField> = buildList {
    CpuKeys.forEachIndexed { i, key ->
        val policies = cpus.filter { it.key == key }
        if (policies.isEmpty()) return@forEachIndexed
        val label = Fmt.clusterLabel(key).removeSuffix("封顶")
        val cpu = policies.first()
        val percent = SceneCapConfig.automaticPercent(conf, scene, i)
        val preset = Fmt.sceneLabel(Fmt.sceneCapKhz(cpu, percent, 100), cpu.ceilingKhz)
        val requested = values[i]
        val target = Fmt.sceneFrequencyKhz(cpu, requested)
        val available = cpu.freqs.filter { it > 0 }.distinct().sorted()
        val options = if (available.isEmpty() || policies.size != 1) emptyList()
            else (available.drop(1) + cpu.ceilingKhz).distinct().sortedDescending()
        val text = when {
            policies.size != 1 -> "多簇共享，暂不支持单独选档"
            available.isEmpty() -> "频率表不可用"
            requested == 0L -> "自动 · $preset"
            else -> Fmt.sceneLabel(target, cpu.ceilingKhz)
        }
        add(SceneField(label, i, options, cpu.ceilingKhz, preset, text))
    }
    val table = gpu.filter { it > 0 }.distinct().sorted()
    if (table.isNotEmpty()) {
        val max = table.last()
        val percent = SceneCapConfig.automaticPercent(conf, scene, 4)
        val baseline = Fmt.sceneFrequencyHz(table, max * percent / 100)
        val preset = if (baseline <= table.first() && baseline < max) "最低频保护" else Fmt.sceneLabel(baseline, max, true)
        val selected = Fmt.sceneFrequencyHz(table, values[4])
        val summary = when {
            values[4] == 0L -> "自动 · $preset"
            selected <= table.first() && selected < max -> "最低频保护"
            else -> Fmt.sceneLabel(selected, max, true)
        }
        add(SceneField("GPU", 4, (table.drop(1) + max).distinct().sortedDescending(), max, preset, summary))
    }
}

@Composable
private fun ScenePicker(field: SceneField, current: Long, editing: Boolean, change: (Long) -> Unit) {
    var open by remember { mutableStateOf(false) }
    FieldLabel(field.label)
    ColGap(4)
    if (field.frequencies.isEmpty() || !editing) {
        HintText(field.summary)
    } else {
        SelectField(field.summary) { open = true }
        if (open) {
            val options = listOf(0L) + field.frequencies
            ChoiceDialog(
                show = true,
                title = "${field.label}频率上限",
                options = options.map { hz ->
                    when (hz) {
                        0L -> "自动 · ${field.preset}"
                        field.top -> Fmt.sceneLabel(hz, field.top, field.column == 4) + " · 不额外限制"
                        else -> Fmt.sceneLabel(hz, field.top, field.column == 4)
                    }
                },
                selected = options.indexOf(current),
                onPick = { index -> options.getOrNull(index)?.let(change) },
                onDismiss = { open = false },
            )
        }
    }
    ColGap(12)
}

private fun Map<String, String>.pct(key: String, default: Int, range: IntRange) =
    (this[key]?.trim()?.toIntOrNull() ?: default).coerceIn(range)

private fun estimate(cpus: List<CpuCluster>, conf: Map<String, String>, multiplier: Int): String? {
    val values = cpus.mapNotNull { cpu ->
        val pct = conf.pct(Fmt.clusterConfKey(cpu.key), CpuDefaults[cpu.key] ?: 50, 1..100)
        val cap = Fmt.sceneCapKhz(cpu, pct, multiplier)
        if (cap == 0L) null else "${cpu.pol} ${Fmt.freqTextKhz(cap)}"
    }
    return if (values.isEmpty()) null else "估算：${values.joinToString(" · ")}"
}

@Composable
private fun OpsCard(vm: AppVm) {
    val conf by vm.conf.collectAsStateWithLifecycle()
    val orig by vm.orig.collectAsStateWithLifecycle()
    val saving by vm.saving.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val waltBusy by vm.waltBusy.collectAsStateWithLifecycle()
    val modeTarget by vm.modeTarget.collectAsStateWithLifecycle()
    val dirty = remember(conf, orig) { vm.dirtyKeys.size }

    SettingCard(title = "操作", trailing = { DirtyChip(dirty) }) {
        WeightedRow {
            SecondaryBtn(
                text = "还原",
                modifier = Modifier.weight(1f),
                enabled = dirty > 0 && !saving,
            ) { vm.revertAll() }
            PrimaryBtn(
                text = if (dirty > 0) "保存 ($dirty)" else "保存",
                modifier = Modifier.weight(1f),
                enabled = dirty > 0 && !saving && !waltBusy && modeTarget == null && !busy,
            ) { vm.saveConf() }
        }
        ColGap(10)
        SecondaryBtn(
            text = "手动重启守护",
            modifier = Modifier.fillMaxWidth(),
            enabled = !busy && !waltBusy && !saving && modeTarget == null &&
                LimitMode.fromWire(orig["LIMIT_MODE"])?.let { it != LimitMode.Off } == true,
        ) { vm.restartDaemon() }
        ColGap(12)
        HintText("守护运行时自动读取已保存的限频配置；关闭限频时只保存，不会启动守护。")
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 配置备份卡（§3.6）
// ─────────────────────────────────────────────────────────────────────────────

@Composable
private fun BackupCard(vm: AppVm) {
    val available by vm.bakAvailable.collectAsStateWithLifecycle()
    val hint by vm.bakHint.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val saving by vm.saving.collectAsStateWithLifecycle()
    val waltBusy by vm.waltBusy.collectAsStateWithLifecycle()
    val modeTarget by vm.modeTarget.collectAsStateWithLifecycle()
    var confirm by remember { mutableStateOf(false) }

    SettingCard(title = "配置备份") {
        CardDesc(
            "安装/升级不会覆盖当前 powerd.conf，新包自带的配置保存在 powerd.conf.bak。" +
                "想回到包内默认值时点下面的按钮，当前配置会另存为 powerd.conf.prev。"
        )
        ColGap(12)
        PrimaryBtn(
            text = "还原为包内配置",
            modifier = Modifier.fillMaxWidth(),
            enabled = available && !busy && !saving && !waltBusy && modeTarget == null,
        ) { confirm = true }
        if (hint.isNotEmpty()) {
            ColGap(8)
            HintText(hint)
        }
    }

    ConfirmDialog(
        show = confirm,
        text = "用 powerd.conf.bak 覆盖当前配置并按配置应用限频模式？\n当前配置会另存为 powerd.conf.prev",
        onConfirm = {
            confirm = false
            vm.restoreFromBackup {}
        },
        onDismiss = { confirm = false },
    )
}
