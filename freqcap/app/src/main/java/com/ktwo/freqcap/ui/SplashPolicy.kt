package com.ktwo.freqcap.ui

import android.content.Context

/**
 * 开屏公益图显示规则：30 分钟内打开过就跳过。
 * 记录最近一次展示时间（SharedPreferences），间隔未到不弹。
 */
object SplashPolicy {

    private const val PREF = "k2_splash"
    private const val KEY_LAST = "last_show"

    /** 30 分钟内不重复展示。 */
    const val INTERVAL_MS = 30L * 60L * 1000L

    fun shouldShow(ctx: Context, adsDisabled: Boolean): Boolean {
        if (adsDisabled) return false
        val p = ctx.getSharedPreferences(PREF, Context.MODE_PRIVATE)
        val last = p.getLong(KEY_LAST, 0L)
        val now = System.currentTimeMillis()
        if (now - last < INTERVAL_MS) return false
        p.edit().putLong(KEY_LAST, now).apply()
        return true
    }
}
