package com.ktwo.freqcap.ui.screens

import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.CollapsibleHeader
import com.ktwo.freqcap.ui.NumberField
import com.ktwo.freqcap.ui.PctSliderField
import com.ktwo.freqcap.ui.SectionTitle
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SwitchField
import com.ktwo.freqcap.util.Fmt

/**
 * 日用配置尾部的两张折叠卡：辅助调速器（§3.3.4）+ 场景化配置（§3.3.5）。
 * 被 ConfigScreen 的「日用配置」子页内嵌调用，自身不做页面滚动。
 */

/** 场景滑杆定义：标签 / 配置键 / 范围 / 默认值（顺序与 §3.3.5 表格一致）。 */
private class SceneSlider(
    val label: String,
    val key: String,
    val range: IntRange,
    val def: Int,
)

private val SceneSliders = listOf(
    SceneSlider("息屏上限", "SCENE_STATIC_PCT", 5..100, 25),
    SceneSlider("视频上限", "SCENE_MEDIA_PCT", 20..100, 44),
    SceneSlider("音乐上限", "SCENE_MUSIC_PCT", 20..100, 40),
    SceneSlider("社交通讯上限", "SCENE_SOCIAL_PCT", 20..100, 55),
    SceneSlider("阅读上限", "SCENE_READING_PCT", 20..100, 35),
    SceneSlider("导航上限", "SCENE_NAV_PCT", 20..100, 65),
    SceneSlider("相机上限", "SCENE_CAMERA_PCT", 20..100, 100),
)

/** 原样读取配置值（保留空串，便于输入框清空后重新输入）。 */
private fun Map<String, String>.confRaw(key: String, def: String = ""): String = this[key] ?: def

/** 读整数配置值，非法或空串回退默认。 */
private fun Map<String, String>.confNum(key: String, def: Int): Int =
    (this[key] ?: "").trim().toIntOrNull() ?: def

/** 读 0/1 开关配置。 */
private fun Map<String, String>.confFlag(key: String, def: Boolean = false): Boolean {
    val v = (this[key] ?: "").trim()
    if (v.isEmpty()) return def
    return v == "1" || v.equals("true", ignoreCase = true)
}

@Composable
fun AuxSceneSection(vm: AppVm) {
    // 订阅配置快照：拖动滑杆 / 切换开关后即时重组。
    val conf by vm.conf.collectAsStateWithLifecycle()
    val clusters by vm.clusters.collectAsStateWithLifecycle()

    var auxExpanded by remember { mutableStateOf(false) }
    var sceneExpanded by remember { mutableStateOf(false) }

    // ── 辅助调速器 ───────────────────────────────────────────────────────
    val auxOn = conf.confFlag("AUX_ENABLED")
    SettingCard {
        CollapsibleHeader(
            title = "辅助调速器",
            expanded = auxExpanded,
            onToggle = { auxExpanded = !auxExpanded },
            enabledTag = if (auxOn) "已启用" else null,
        )
        if (auxExpanded) {
            ColGap(10)
            SwitchField(
                label = "启用辅助调速器",
                checked = auxOn,
                summary = "保持当前调速器不变，仅按负载动态调整频率上限",
            ) { vm.setConf("AUX_ENABLED", if (it) "1" else "0") }
            if (auxOn) {
                val up = conf.confNum("AUX_UP", 70).coerceIn(30, 100)
                PctSliderField(
                    label = "升频触发负载",
                    value = up,
                    range = 30..100,
                    hint = "负载高于该值时上调频率上限",
                ) { vm.setConf("AUX_UP", it.toString()) }

                val down = conf.confNum("AUX_DOWN", 45).coerceIn(10, 90)
                PctSliderField(
                    label = "降频触发负载",
                    value = down,
                    range = 10..90,
                    hint = "负载低于该值时下调频率上限",
                ) { vm.setConf("AUX_DOWN", it.toString()) }

                val floor = conf.confNum("AUX_FLOOR", 30).coerceIn(20, 100)
                PctSliderField(
                    label = "辅助下限",
                    value = floor,
                    range = 20..100,
                    hint = "频率上限最多下探到日用封顶的该百分比",
                ) { vm.setConf("AUX_FLOOR", it.toString()) }

        // —— Scene 风格调参（步进 / 滞回 / prime 上浮 / 温度保护）——
                NumberField(
                    label = "升档步进",
                    value = vm.confEdit("AUX_STEP_UP", "1"),
                    unit = "档",
                    summary = "一次采样最多升几档；负载超过阈值+10 时翻倍",
                    onValueChange = { vm.setConf("AUX_STEP_UP", it) },
                )
                NumberField(
                    label = "降档步进",
                    value = vm.confEdit("AUX_STEP_DOWN", "1"),
                    unit = "档",
                    summary = "一次采样最多降几档",
                    onValueChange = { vm.setConf("AUX_STEP_DOWN", it) },
                )
                NumberField(
                    label = "降档滞回",
                    value = vm.confEdit("AUX_HYST", "0"),
                    unit = "%",
                    summary = "0 关闭；>0 时降档需负载低于阈值-该值，防止边缘抖动",
                    onValueChange = { vm.setConf("AUX_HYST", it) },
                )
                NumberField(
                    label = "大核阈值上浮",
                    value = vm.confEdit("AUX_PRIME_BIAS", "5"),
                    unit = "%",
                    summary = "prime 簇升档阈值 = 升频触发 + 该值，大核更难被压",
                    onValueChange = { vm.setConf("AUX_PRIME_BIAS", it) },
                )
                NumberField(
                    label = "温度强制降档",
                    value = vm.confEdit("AUX_TEMP_C", "0"),
                    unit = "℃",
                    summary = "0 关闭；CPU 超过该温度时无条件逐步降档",
                    onValueChange = { vm.setConf("AUX_TEMP_C", it) },
                )

                    }
                }
    }

    // ── 场景化配置 ───────────────────────────────────────────────────────
    val sceneOn = conf.confFlag("SCENE_ENABLED")
    val cpus = clusters?.cpu ?: emptyList()
    val bigOffset = conf.confNum("SCENE_BIG_OFFSET", 5)

    SettingCard {
                CollapsibleHeader(
                    title = "场景化配置",
                    expanded = sceneExpanded,
                    onToggle = { sceneExpanded = !sceneExpanded },
                    enabledTag = if (sceneOn) "已启用" else null,
                )
                if (sceneExpanded) {
                    ColGap(10)
                    SwitchField(
                        label = "启用场景化配置",
                        checked = sceneOn,
                        summary = "在日用封顶之上按前台场景再夹一层上限",
                    ) { vm.setConf("SCENE_ENABLED", if (it) "1" else "0") }
                    if (!sceneOn) {
                        CardDesc("场景化配置未启用：下面的比例不会参与限频；打开开关并保存后重启守护生效。")
                    }
                    if (sceneOn) {
                        for (s in SceneSliders) {
                            val pct = conf.confNum(s.key, s.def).coerceIn(s.range)
                            PctSliderField(
                                label = s.label,
                                value = pct,
                                range = s.range,
                                hint = Fmt.sceneLine(cpus, pct, bigOffset),
                            ) { nv -> vm.setConf(s.key, nv.toString()) }
                        }

                        NumberField(
                            label = "场景最小驻留",
                            value = conf.confRaw("SCENE_MIN_DWELL_SEC", "3"),
                            unit = "秒",
                            summary = "切换场景前的最短停留，防止来回抖动",
                        ) { vm.setConf("SCENE_MIN_DWELL_SEC", it) }

                        NumberField(
                            label = "大核额外下调",
                            value = conf.confRaw("SCENE_BIG_OFFSET", "5"),
                            unit = "%",
                            summary = "prime 簇在场景比例上再下调该值；0 表示大核与小核同比例",
                        ) { vm.setConf("SCENE_BIG_OFFSET", it) }

                        NumberField(
                            label = "顶档削频档数",
                            value = conf.confRaw("TOP_SHAVE", "0"),
                            unit = "档",
                            summary = "非 prime 簇夹掉最顶 N 个频点，0 关闭",
                        ) { vm.setConf("TOP_SHAVE", it) }

                SwitchField(
                    label = "削频保护 prime 簇",
                    checked = conf.confFlag("TOP_SHAVE_PROTECT_PRIME", true),
                    summary = "开启后最高性能簇不参与顶档削频",
                ) { vm.setConf("TOP_SHAVE_PROTECT_PRIME", if (it) "1" else "0") }
            }
            ColGap(4)
            CardDesc("包名分类在「应用」Tab 中维护；比例与名单修改后需重启守护才生效。")
        }
    }

}
