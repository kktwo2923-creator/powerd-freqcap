package com.ktwo.freqcap.data

/**
 * 前台应用检测：唯一事实源是模块侧 `run/app_fg`（由 fgd 守护写入）。
 *
 * 模块（bin / sh 引擎）与 App 都读同一份记录，避免两边各自 dumpsys 得出不同结论。
 * App 不再自己探测、也不在退到后台时删除该文件（fgd 负责维护）。
 */
object Detect {

    data class Foreground(
        val pkg: String,
        val activity: String,
        val source: String,
        val costMs: Long,
        val screenOn: Boolean,
        val isHome: Boolean = false,
        val isPip: Boolean = false,
        val displayId: Int = 0,
    )

    private val IGNORED = setOf("android", "com.android.systemui")
    private val IGNORED_PREFIX = listOf(
        "com.android.launcher",
        "com.oplus.launcher",
        "com.coloros.launcher",
        "com.google.android.apps.nexuslauncher",
        "com.miui.home",
    )

    private const val MAX_AGE_SEC = 4L

    /** 只读模块的前台记录；过期/缺失返回 null，由 UI 显示“前台守护未运行”。 */
    suspend fun foreground(): Foreground? {
        val started = System.currentTimeMillis()
        val dir = runCatching { Shell.moduleDir() }.getOrNull() ?: return null
        val out = runCatching {
            Shell.exec(
                "f=" + Shell.q("$dir/run/app_fg") + "; " +
                    "if [ -s \"\$f\" ]; then read ts pkg sl < \"\$f\" 2>/dev/null; " +
                    "case \"\$ts\" in ''|*[!0-9]*) ts=0;; esac; now=\$(date +%s); " +
                    // now>=ts 必须显式判断：写端时钟回拨/超前时 now-ts 为负，
                    // 原来的 -le 4 会把「未来时间戳」当成新鲜数据。
                    "if [ -n \"\$pkg\" ] && [ \$((now-ts)) -ge 0 ] && [ \$((now-ts)) -le $MAX_AGE_SEC ]; then " +
                    "printf '%s %s\n' \"\$pkg\" \"\${sl:-0}\"; fi; fi"
            )
        }.getOrNull().orEmpty().trim()
        val cost = System.currentTimeMillis() - started
        if (out.isEmpty()) return null
        val parts = out.split(' ')
        val pkg = parts.getOrNull(0).orEmpty()
        if (pkg.isEmpty()) return null
        val sleeping = parts.getOrNull(1) == "1"
        val home = pkg in IGNORED || IGNORED_PREFIX.any { pkg.startsWith(it) }
        return Foreground(
            pkg = if (home) "" else pkg,
            activity = "",
            source = "daemon",
            costMs = cost,
            screenOn = !sleeping,
            isHome = home,
        )
    }

    suspend fun clearPublished() = Unit

    fun parse(raw: String): Pair<String, String>? = null

    /** 独立查询亮屏状态（首页展示用）。读不到时按亮屏处理，避免误报熄屏。 */
    suspend fun screenOn(): Boolean {
        val out = runCatching {
            Shell.exec(
                "b=\$(cat /sys/class/backlight/*/brightness 2>/dev/null | head -1); " +
                    "if [ -n \"\$b\" ]; then [ \"\$b\" != \"0\" ] && echo on || echo off; " +
                    "else dumpsys power 2>/dev/null | grep -q -E 'mWakefulness=(Asleep|Dozing)' && echo off || echo on; fi"
            )
        }.getOrDefault("").trim()
        return out != "off"
    }
}
