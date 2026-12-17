package com.ktwo.freqcap.ui.screens

import androidx.compose.runtime.Composable
import com.ktwo.freqcap.data.Freshness
import com.ktwo.freqcap.data.LimitMode
import com.ktwo.freqcap.data.RuntimeSample
import com.ktwo.freqcap.data.SmartStage
import com.ktwo.freqcap.data.TelemetrySnapshot
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.KeyValueRow
import com.ktwo.freqcap.ui.SettingCard
import java.util.Locale

@Composable
internal fun SmartStatusCard(sample: TelemetrySnapshot, configuredMode: LimitMode?) {
    if (configuredMode != LimitMode.Advanced && sample.runtimeMode != LimitMode.Advanced) return
    SettingCard(title = "智能决策", icon = Icons.Chip) {
        val live = sample.liveStatus
        val smart = live?.smart
        if (smart == null) {
            CardDesc(when {
                sample.runtimeSample == RuntimeSample.Stopped -> "守护未运行。"
                sample.freshness == Freshness.Stale -> "状态已过期，不显示旧判定。"
                live == null || live.limitMode != LimitMode.Advanced -> "等待智能模式的实时样本。"
                else -> "当前模块未提供智能诊断。"
            })
        } else {
            KeyValueRow("当前档位", smart.stage.label)
            sample.liveStatus?.energy?.let { em ->
                KeyValueRow("能效策略", em.mode.label)
                if (em.mode != com.ktwo.freqcap.data.EnergyMode.Off) {
                    if (em.mode != com.ktwo.freqcap.data.EnergyMode.Compat)
                        CardDesc("原生模型 ${em.ready} 簇 · 候选 ${em.candidates} 簇 · 选中 ${em.selected} 簇")
                    if (em.compatReady > 0 || em.mode == com.ktwo.freqcap.data.EnergyMode.Compat)
                        CardDesc("兼容频表 ${em.compatReady} 簇 · 候选 ${em.compatCandidates} 簇 · 选中 ${em.compatSelected} 簇")
                    if (em.mode == com.ktwo.freqcap.data.EnergyMode.Auto) {
                        KeyValueRow("自动应用", "连续 ${em.autoStreak} / 3 · 已生效 ${em.autoApplied} 簇")
                    }
                    com.ktwo.freqcap.ui.HintText("配置 → 能效中心可查看本轮原因。选中不等于写入成功。")
                }
            }
            when (smart.stage) {
                SmartStage.Gaming, SmartStage.Exempt -> CardDesc("已交还 FreqCap 自己施加的上限。")
                SmartStage.Waiting -> CardDesc("负载样本不足，暂按配置与场景上限运行。")
                else -> {
                    fun pct(v: Int?) = v?.let { "$it%" } ?: "—"
                    fun temp(v: Int?) = v?.let { String.format(Locale.ROOT, "%.1f °C", it / 1000.0) } ?: "—"
                    KeyValueRow("CPU 平均 / 最忙核心", "${pct(smart.cpuAveragePct)} / ${pct(smart.cpuPeakPct)}")
                    KeyValueRow("GPU 负载", pct(smart.gpuPct))
                    if (smart.socMilliC != null || smart.skinMilliC != null) {
                        KeyValueRow("芯片 / 外壳温度", "${temp(smart.socMilliC)} / ${temp(smart.skinMilliC)}")
                    }
                    when (smart.learningEnabled) {
                        false -> CardDesc("时段学习已关闭。实时负载、温度保护仍生效。")
                        true -> CardDesc(if (smart.learnedBucket == null) "没有可信的历史时段样本，先按实时信号决策。"
                            else "时段样本置信度 ${pct(smart.confidence?.div(10))}；省电倾向 ${pct(smart.alpha?.div(10))}。")
                        null -> Unit
                    }
                    smart.reducedPolicies?.let {
                        CardDesc(if (it == 0) "本轮没有比配置或场景上限更低的可用频点。"
                            else "本轮进一步下调 $it 簇目标。是否生效以下方节点回读为准。")
                    }
                    if (live.fg.isBlank() && live.screen == "on") CardDesc("前台未识别：仍按实时信号决策，本轮不学习。")
                }
            }
        }
    }
}
