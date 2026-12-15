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
                summary = "「限频」和「智能」均可用，不受 CPU 场景倍率影响。游戏、忽略应用及关闭限频时交还系统。",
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

    if (mode != LimitMode.Off) {
        SectionTitle("场景倍率")
        SettingCard {
            val sceneEnabled = conf["SCENE_ENABLED"]?.trim() == "1"
            SwitchField(
                label = "启用场景限频",
                checked = sceneEnabled,
                summary = "普通应用按配置上限；只对明确分类或息屏应用叠加倍率。100% 不再下调。",
            ) { vm.setConf("SCENE_ENABLED", if (it) "1" else "0") }
            HintText("未分类应用不叠加倍率；分类在「应用」维护。游戏命中时仅撤销 KTU 自己的 CPU / GPU 上限。")
            if (sceneEnabled) {
                ColGap(10)
                for (scene in SceneSliders) {
                    val pct = conf.pct(scene.key, scene.default, scene.range)
                    PctSliderField(
                        label = scene.label,
                        value = pct,
                        range = scene.range,
                        hint = estimate(cpus, conf, pct),
                    ) { vm.setConf(scene.key, it.toString()) }
                }
            }
        }
    } else {
        SettingCard(title = "场景倍率") { HintText("当前「关闭限频」，场景倍率仍可在开启后使用。") }
    }
}

private val CpuKeys = listOf("big", "mid2", "mid", "little")
private val CpuDefaults = mapOf("big" to 44, "mid2" to 50, "mid" to 48, "little" to 60)
private data class SceneSlider(val label: String, val key: String, val default: Int, val range: IntRange = 1..100)
private val SceneSliders = listOf(
    SceneSlider("息屏", "SCENE_STATIC_PCT", 30),
    SceneSlider("视频", "SCENE_MEDIA_PCT", 35),
    SceneSlider("音乐", "SCENE_MUSIC_PCT", 40),
    SceneSlider("社交通讯", "SCENE_SOCIAL_PCT", 55),
    SceneSlider("阅读", "SCENE_READING_PCT", 35),
    SceneSlider("导航", "SCENE_NAV_PCT", 65),
    SceneSlider("相机", "SCENE_CAMERA_PCT", 100),
)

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
