package com.ktwo.freqcap.data

/** Authorization and Android's active service connection are separate observations. */
internal data class ForegroundAssistLink(val enabled: Boolean?, val connected: Boolean?) {
    fun message(runtime: Status?): String = when {
        enabled == false -> "未授权 · 可在系统设置开启；核心仍可用 top-app 识别"
        connected == false && enabled == true -> "已授权 · 等待 Android 连接；核心仍可用 top-app 识别"
        connected == true && runtime?.screen == "off" -> "已连接 · 息屏暂停前台采样"
        connected == true && runtime?.fgSource == ForegroundSource.Accessibility -> "已连接 · 核心正在使用无障碍前台提示"
        connected == true && runtime?.fgSource == ForegroundSource.TopAppCpuset -> "已连接 · 暂无可用提示，核心正在用 top-app"
        connected == true && runtime?.fgSource == ForegroundSource.Legacy -> "已连接 · 核心正在用旧版兼容提示"
        connected == true && runtime?.screen == "on" && runtime.fg.isBlank() ->
            "已连接 · 暂未识别前台，切到单个应用后等待一个检测周期"
        connected == true -> "已连接 · 等待核心读取前台提示"
        enabled == true -> "已授权 · 连接状态暂不可读"
        else -> "无法确认授权 · 可点此查看系统无障碍设置"
    }
}
