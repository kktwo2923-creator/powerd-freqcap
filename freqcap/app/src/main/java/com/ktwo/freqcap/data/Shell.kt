package com.ktwo.freqcap.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withContext
import java.io.BufferedReader
import java.io.InputStreamReader
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/** root 通道：所有与模块的交互都通过 su -c 执行 shell 完成。 */
object Shell {

    class ApiException(message: String) : Exception(message)

    class NoRootException : Exception("无法获取 root 权限")

    class NoModuleException(val diag: String) : Exception("找不到模块目录")

    /** 候选模块目录（与 WebUI 的探测顺序一致）。 */
    private val CANDIDATES = listOf(
        "/data/adb/modules/powerd_freqcap",
        "/data/adb/ap/modules/powerd_freqcap",
        "/data/adb/ksu/modules/powerd_freqcap",
    )

    @Volatile
    private var modDir: String? = null

    /** root 可执行文件候选（KernelSU / APatch / Magisk / 系统自带）。 */
    private val SU_CANDIDATES = listOf(
        "su",
        "/system/bin/su",
        "/system/xbin/su",
        "/data/adb/ksu/bin/su",
        "/data/adb/ap/bin/su",
        "/data/adb/magisk/su",
    )

    @Volatile
    private var suPath: String? = null

    private suspend fun resolveSu(): String {
        suPath?.let { return it }
        for (cand in SU_CANDIDATES) {
            val ok = try {
                val p = ProcessBuilder(cand, "-c", "echo K2ROOT").redirectErrorStream(true).start()
                p.outputStream.close()
                // 先起读线程再 waitFor：su 首次授权会弹 Magisk/KSU 对话框，
                // 同步 readBytes() 会一直阻塞，下面的 6 秒超时永远走不到，
                // 表现就是「打开 APP 卡在加载中」。
                val buf = java.io.ByteArrayOutputStream()
                val reader = thread(isDaemon = true) {
                    try {
                        p.inputStream.copyTo(buf)
                    } catch (_: Exception) {
                    }
                }
                val finished = p.waitFor(6, TimeUnit.SECONDS)
                if (!finished) {
                    p.destroyForcibly()
                    reader.join(300)
                    false
                } else {
                    reader.join(500)
                    buf.toString(Charsets.UTF_8.name()).contains("K2ROOT")
                }
            } catch (e: Exception) {
                false
            }
            if (ok) {
                suPath = cand
                return cand
            }
        }
        throw NoRootException()
    }

    /** 重置缓存的 su 与模块目录（用于「重试」）。 */
    fun reset() {
        suPath = null
        modDir = null
    }

    fun q(s: String): String = "'" + s.replace("'", "'\\''") + "'"

    /** 限流闸门：最多 3 条 su 并发（再多会挤爆 root 进程池，太少又拖慢启动）。 */
    private val execGate = Semaphore(3)

    /** 执行一条 shell 命令，返回 stdout（stderr 丢弃，与 WebUI 只看 stdout 的行为一致）。 */
    suspend fun exec(cmd: String, timeoutMs: Long = 20_000): String = withContext(Dispatchers.IO) {
      execGate.withPermit {
        execInner(cmd, timeoutMs)
      }
    }

    private suspend fun execInner(cmd: String, timeoutMs: Long): String = withContext(Dispatchers.IO) {
        val su = suPath ?: resolveSu()
        val pb = ProcessBuilder(su, "-c", cmd).redirectErrorStream(false)
        val proc = try {
            pb.start()
        } catch (e: Exception) {
            suPath = null
            throw NoRootException()
        }
        proc.outputStream.close()
        val sb = StringBuilder()
        val reader = thread(isDaemon = true) {
            try {
                BufferedReader(InputStreamReader(proc.inputStream, Charsets.UTF_8)).useLines { lines ->
                    lines.forEach { sb.append(it).append('\n') }
                }
            } catch (_: Exception) {
            }
        }
        val errReader = thread(isDaemon = true) {
            try {
                proc.errorStream.readBytes()
            } catch (_: Exception) {
            }
        }
        val finished = proc.waitFor(timeoutMs, TimeUnit.MILLISECONDS)
        if (!finished) {
            proc.destroy()
            proc.waitFor(2, TimeUnit.SECONDS)
            if (proc.isAlive) proc.destroyForcibly()
            reader.join(500)
            errReader.join(500)
            throw ApiException("执行超时")
        }
        reader.join(1_000)
        errReader.join(1_000)
        sb.toString()
    }

    private val dirMutex = Mutex()

    /** 探测模块目录（结果缓存 + 单飞，避免启动时并发探测打爆 root 通道）。 */
    suspend fun moduleDir(force: Boolean = false): String {
        modDir?.let { if (!force) return it }
        return dirMutex.withLock {
            modDir?.let { if (!force) return@withLock it }
            probeModuleDir()
        }
    }

    private suspend fun probeModuleDir(): String {
        for (dir in CANDIDATES) {
            val out = try {
                exec("test -f " + q("$dir/webroot/api.sh") + " && echo OK")
            } catch (e: Exception) {
                ""
            }
            if (out.lineSequence().any { it.trim() == "OK" }) {
                modDir = dir
                return dir
            }
        }
        val scan = try {
            exec(
                listOf(
                    "for r in /data/adb/modules /data/adb/ap/modules /data/adb/ksu/modules; do",
                    "  [ -d \"\$r\" ] || continue",
                    "  for d in \"\$r\"/*; do",
                    "    [ -d \"\$d\" ] || continue",
                    "    if [ -f \"\$d/webroot/api.sh\" ] && grep -q \"^id=powerd_freqcap\$\" \"\$d/module.prop\" 2>/dev/null; then echo \"\$d\"; exit 0; fi",
                    "  done",
                    "done",
                    "exit 1",
                ).joinToString("\n")
            )
        } catch (e: Exception) {
            ""
        }.trim()
        if (scan.isNotEmpty()) {
            modDir = scan
            return scan
        }
        val diag = try {
            exec(
                listOf(
                    "echo '--- 候选路径检查 ---'",
                    CANDIDATES.joinToString("\n") {
                        "if [ -f ${q("$it/webroot/api.sh")} ]; then echo 'OK: $it'; else echo 'MISS: $it'; fi"
                    },
                    "echo '--- /data/adb/modules 下已安装模块 ---'",
                    "ls /data/adb/modules 2>/dev/null || echo '(不可读或不存在)'",
                ).joinToString("\n")
            )
        } catch (e: Exception) {
            "诊断执行失败: ${e.message}"
        }
        throw NoModuleException(diag)
    }

    /** 调用 api.sh 子命令；stdout 以 ERR: 开头则抛 ApiException。 */
    suspend fun api(vararg args: String): String {
        val dir = moduleDir()
        val cmd = buildString {
            append("sh ").append(q("$dir/webroot/api.sh"))
            for (a in args) append(' ').append(q(a))
        }
        val out = exec(cmd)
        if (out.startsWith("ERR:")) throw ApiException(out.removePrefix("ERR:").trim())
        return out
    }

    /** 直接执行模块目录下的任意 shell（用于读文件等）。 */
    suspend fun moduleShell(script: String): String {
        val dir = moduleDir()
        return exec("MODDIR=" + q(dir) + "\n" + script)
    }
}
