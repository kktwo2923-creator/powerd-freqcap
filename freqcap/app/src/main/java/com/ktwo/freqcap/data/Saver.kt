package com.ktwo.freqcap.data

import org.json.JSONObject
import org.json.JSONTokener

/** state、game_off 是配置；游戏中 effective、saver 都可能为 0。 */
internal data class SaverStatus(
    val state: Boolean,
    val gameOff: Boolean,
    val game: Boolean,
    val effective: Boolean,
    val saver: Boolean,
    val timeoutMs: Long,
    val overlay: Boolean,
    val watcher: Boolean,
    val charging: Boolean? = null,
    val targetColor: String? = null,
) {
    // Report the acknowledged tint, not the configured non-charging fallback.
    private fun iconLabel(): String = when {
        charging == true && targetColor == "0xff00bd13" -> "电池图标：充电绿"
        charging == false && targetColor == "0xccffffff" -> "电池图标：浅色"
        charging == false && targetColor == "0xe6000000" -> "电池图标：深色"
        else -> "省电图标已调整"
    }

    fun message(): String = when {
        !state -> "常态省电已关闭"
        !watcher -> "省电服务未运行，请检查配套模块"
        gameOff && game && !effective -> if (saver) "游戏中已暂停 · 系统省电仍开启" else "游戏中已暂停 · 系统省电已关闭"
        !saver -> "系统省电未开启，不会自动开启"
        !effective -> "常态省电尚未生效"
        !overlay -> "省电图标调整未生效"
        timeoutMs <= 0 -> "息屏时间未确认"
        else -> {
            val duration = when {
                timeoutMs % 60_000L == 0L -> "${timeoutMs / 60_000} 分钟"
                timeoutMs % 1_000L == 0L -> "${timeoutMs / 1_000} 秒"
                else -> "$timeoutMs 毫秒"
            }
            "${iconLabel()} · ${duration}后息屏"
        }
    }
}

internal enum class SaverSetting {
    Main;

    fun value(status: SaverStatus) = status.state
    fun args(on: Boolean) = listOf(if (on) "on" else "off")
    val wireKey get() = "state"
}

private fun saverResponse(raw: String): JSONObject {
    val tokens = JSONTokener(raw)
    val json = tokens.nextValue() as? JSONObject
    require(json != null && tokens.nextClean() == '\u0000' && json.opt("ok") == true)
    return json
}

internal fun parseSaverStatus(raw: String): SaverStatus {
    val json = saverResponse(raw)
    require(!json.has("protocol") || json.opt("protocol") == 2)
    fun bit(key: String): Boolean = when (json.opt(key)) {
        1 -> true
        0 -> false
        else -> throw IllegalArgumentException("省电状态字段异常：$key")
    }
    val timeout = json.opt("timeout")
    require(timeout is Int || timeout is Long)
    return SaverStatus(
        state = bit("state"), gameOff = bit("game_off"), game = bit("game"),
        effective = bit("effective"), saver = bit("saver"), timeoutMs = (timeout as Number).toLong(),
        overlay = bit("overlay"), watcher = bit("watcher"),
        charging = if (json.has("charging")) bit("charging") else null,
        targetColor = (json.opt("target_color") as? String)?.lowercase(),
    )
}

/** 1504 只接受匹配本次操作的回执，1506 返回 OK；两者仍须回读 status。 */
internal fun checkSaverReply(raw: String, setting: SaverSetting, on: Boolean) {
    val key = setting.wireKey
    val reply = raw.trim()
    require(reply == "OK" || reply == "$key=${if (on) 1 else 0}") { "省电设置回执不符" }
}
