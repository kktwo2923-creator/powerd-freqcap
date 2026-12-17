package com.ktwo.freqcap.data

/** No write is authorized by this message; the guarded save re-reads the plan. */
internal fun energyBlockReason(code: Int, saved: Map<String, String>, key: String, value: String,
                              plan: EnergyPlan?, topology: Clusters?): String? {
    if (energyWritePermitted(code, saved, key, value, plan, topology)) return null
    val mode = EnergyMode.parse(value)
    if (code < 1412 || !EnergyOptions.read(code, saved).supported) return "未检测到受支持的模块，请更新模块并重启。"
    if (saved[key] == value) return if (key == EM_KEY) "已保存「${mode?.label ?: value}」，实际运行情况见下方守护读数。" else "当前已经是这个设置。"
    if (mode == EnergyMode.Auto && code < 1415) return "观察后自动应用需要模块 1415 或更新版本，更新并重启后再试。"
    if (mode == EnergyMode.Compat && code < 1414) return "兼容应用需要模块 1414 或更新版，刷入模块并重启后再试。"
    if (LimitMode.fromWire(saved["LIMIT_MODE"]) != LimitMode.Advanced) return "请先切换到智能模式。"
    if ((saved["INTERVAL"]?.trim()?.toIntOrNull() ?: 0) !in 1..5) return "请在全局配置将守护检查间隔设为 1–5 秒，并保存。"
    if (plan == null) return "能量表尚未读到，请点击下方「刷新」。"
    if (plan.policies.isEmpty()) return "没有找到 CPU 簇，请核对模块和设备支持。"
    if (plan.policies.any { it.malformed }) return "模型数据未通过校验，请刷新后重试；不写入不可信数据。"
    if (!plan.matches(topology)) return "CPU 簇与频率表不匹配，请刷新后重试。"
    if (key == PASSIVE_KEY) return when {
        saved[EM_KEY] == "off" -> "请先选择「观察」再打开整机对照。"
        plan.ready == plan.policies.size -> "所有簇都有原生模型，不需要无表整机对照。"
        else -> "整机对照需要每个簇都有完整的常规频率表，当前条件不足。"
    }
    if (mode == EnergyMode.Auto) return "没有可验证的原生模型或相邻兼容频点，请刷新后检查各簇频率表。"
    if (mode == EnergyMode.Compat) return if (plan.ready == plan.policies.size)
        "所有簇都有原生模型，请直接选「应用」。" else "无表簇没有可核验的相邻频点，或档位间隔超过 10%，继续使用原智能策略。"
    if (mode == EnergyMode.Apply && plan.ready == 0) return when {
        code < 1414 -> "没有可用内核模型。观察不能生成模型；更新至模块 1414 后可检查兼容应用。"
        code >= 1415 && plan.compatCount(topology) > 0 -> "没有原生模型。选「观察后自动应用」可在建议稳定后自动调节，也可以手动选「兼容应用」。"
        plan.compatCount(topology) > 0 -> "没有可用内核模型，请选择下方「兼容应用」。无需等待观测完成。"
        else -> "没有可用模型，也没有合适的兼容频点。原智能策略仍可使用。"
    }
    return "设备或配置状态已变化，请重新读取。"
}

internal fun EnergyTelemetry.decisionText(): String = when (reason) {
    "screen" -> "息屏或屏幕状态不明，暂停附加调整。"
    "exempt" -> "游戏或豁免应用，已交还模块限制。"
    "foreground" -> "未确认前台或应用策略，暂不额外降档。"
    "sampling" -> "正在建立有效的负载样本。"
    "interval" -> "请把已保存的检查间隔设为 1–5 秒。"
    "power" -> "充电中或电池放电状态不明。"
    "sensor" -> "负载或温度传感器读数不完整。"
    "thermal" -> "正在处理温度约束，不新增降档。"
    "load" -> "当前不是稳定轻载，暂时维持原智能上限。"
    "warming" -> "同一前台连续轻载采样 ${streak ?: 0} / 3。"
    "no_step" -> "当前上限已较低，或下一档不符合条件。"
    "table" -> "没有通过校验的常规频率表。"
    "no_model" -> "守护未读到原生模型，未额外降档。可检查兼容应用。"
    "all_native" -> "所有簇已有模型，兼容策略不降档，请改用「应用」。"
    "observe" -> "已有候选；仅观察不额外写频率。"
    "stabilizing" -> "正在观察，最快的簇已连续 ${autoStreak ?: 0} / 3 次给出同一建议。"
    "verified" -> "节点已确认自动降档 ${autoApplied ?: 0} 簇；其余簇仍按各自条件判断。"
    "unconfirmed" -> "已选中降档建议，尚未确认节点回读。"
    "blocked" -> "已有候选，但受最低频、系统上限或回读状态限制。"
    "selected" -> "已选择额外降档，实际生效以各簇节点回读为准。"
    else -> if (ready == 0) "当前未加载原生模型。观察不能生成模型。" else "是否实际降档，以各簇节点回读为准。"
}
