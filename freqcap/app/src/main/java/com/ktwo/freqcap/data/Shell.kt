package com.ktwo.freqcap.data

import kotlinx.coroutines.CancellationException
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

    /** 仅扫描已经生效的模块目录，不读取待重启的 modules_update。 */
    private val CANDIDATES = listOf(
        "/data/adb/modules/powerd_freqcap",
        "/data/adb/ap/modules/powerd_freqcap",
        "/data/adb/ksu/modules/powerd_freqcap",
    )

    internal data class ModuleEndpoint(val directory: String, val apiPath: String, val versionCode: Int) {
        val isLegacy: Boolean get() = apiPath != NATIVE_API
    }

    private const val NATIVE_API = "app/api.sh"
    private const val LEGACY_API = "webroot/api.sh"
    @Volatile
    private var cachedEndpoint: ModuleEndpoint? = null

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

    private val suMutex = Mutex()

    /** Initial setup is user-triggered and allows time to answer the Root manager. */
    internal suspend fun requestRootForSetup() = withContext(Dispatchers.IO) {
        resolveSu(timeoutMs = 45_000)
        Unit
    }

    private suspend fun resolveSu(timeoutMs: Long = 6_000): String = suMutex.withLock {
        suPath?.let { return@withLock it }
        for (cand in SU_CANDIDATES) {
            val proc = try {
                ProcessBuilder(cand, "-c", "id -u").redirectErrorStream(true).start()
            } catch (_: java.io.IOException) {
                continue // Try another executable only if this one could not start.
            }
            val output = java.io.ByteArrayOutputStream()
            val reader = thread(isDaemon = true) {
                runCatching {
                    proc.inputStream.use { input ->
                        val bytes = ByteArray(1024)
                        while (true) {
                            val n = input.read(bytes)
                            if (n < 0) break
                            if (output.size() + n <= 4096) output.write(bytes, 0, n)
                        }
                    }
                }
            }
            try {
                proc.outputStream.close()
                val limit = android.os.SystemClock.elapsedRealtime() + timeoutMs
                while (proc.isAlive && android.os.SystemClock.elapsedRealtime() < limit) kotlinx.coroutines.delay(50)
                if (proc.isAlive) throw NoRootException()
                reader.join(500)
                if (!reader.isAlive && proc.exitValue() == 0 &&
                    output.toString(Charsets.UTF_8.name()).lineSequence().any { it.trim() == "0" }) {
                    suPath = cand
                    return@withLock cand
                }
                // A denied grant must not trigger requests through other aliases of su.
                throw NoRootException()
            } finally {
                if (proc.isAlive) proc.destroyForcibly()
                runCatching { proc.inputStream.close() }
            }
        }
        throw NoRootException()
    }

    /** 重置缓存的 su 与模块目录（用于「重试」）。 */
    fun reset() {
        suPath = null
        cachedEndpoint = null
    }

    fun q(s: String): String = "'" + s.replace("'", "'\\''") + "'"

    /** 限流闸门：最多 3 条 su 并发（再多会挤爆 root 进程池，太少又拖慢启动）。 */
    private val execGate = Semaphore(3)

    /** 执行一条 shell 命令；默认只接受成功退出且读取完整的 stdout。 */
    suspend fun exec(cmd: String, timeoutMs: Long = 20_000): String = withContext(Dispatchers.IO) {
        execGate.withPermit { execInner(cmd, timeoutMs) }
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
        var readComplete = false
        val reader = thread(isDaemon = true) {
            try {
                BufferedReader(InputStreamReader(proc.inputStream, Charsets.UTF_8)).use { stream ->
                    val buf = CharArray(4096)
                    while (true) {
                        val count = stream.read(buf)
                        if (count < 0) break
                        if (sb.length + count > 4 * 1024 * 1024) return@thread
                        sb.append(buf, 0, count)
                    }
                    readComplete = true
                }
            } catch (_: Exception) {
                // Partial output is never a successful sample.
            }
        }
        val errReader = thread(isDaemon = true) {
            try {
                proc.errorStream.use { stream ->
                    val buf = ByteArray(4096)
                    while (stream.read(buf) >= 0) Unit
                }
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
        errReader.join(300)
        if (reader.isAlive || !readComplete) {
            runCatching { proc.inputStream.close() }
            throw ApiException("命令输出未完整读回")
        }
        val out = sb.toString()
        if (out.startsWith("ERR:")) throw ApiException(out.removePrefix("ERR:").trim())
        val code = proc.exitValue()
        if (code != 0) throw ApiException("模块命令未成功（退出码 $code）")
        out
    }

    private val dirMutex = Mutex()

    internal suspend fun moduleEndpoint(): ModuleEndpoint = cachedEndpoint ?: dirMutex.withLock {
        cachedEndpoint ?: probeModule().also { cachedEndpoint = it }
    }

    suspend fun moduleDir(): String = moduleEndpoint().directory

    private suspend fun probeModule(): ModuleEndpoint {
        // Verify root first: a denied root request is not 'module not installed'.
        withContext(Dispatchers.IO) { resolveSu() }
        val roots = CANDIDATES.map { it.substringBeforeLast('/') }.distinct()
        val script = listOf(
            "probe_module() {",
            "  d=\$1",
            "  [ -d \"\$d\" ] && [ -f \"\$d/module.prop\" ] || return 1",
            "  grep -q '^id=powerd_freqcap$' \"\$d/module.prop\" 2>/dev/null || return 1",
            "  if [ -f \"\$d/$NATIVE_API\" ]; then rel=$NATIVE_API",
            "  elif [ -f \"\$d/$LEGACY_API\" ]; then rel=$LEGACY_API",
            "  else return 1; fi",
            "  code=\$(awk -F= '\$1 == \"versionCode\" {print \$2; exit}' \"\$d/module.prop\")",
            "  case \"\$code\" in ''|*[!0-9]*) code=0 ;; esac",
            "  printf '%s\\t%s\\t%s\\n' \"\$d\" \"\$rel\" \"\$code\"",
            "}",
            "for d in " + CANDIDATES.joinToString(" ") { q(it) } + "; do probe_module \"\$d\" && exit 0; done",
            "for r in " + roots.joinToString(" ") { q(it) } + "; do",
            "  for d in \"\$r\"/*; do probe_module \"\$d\" && exit 0; done",
            "done",
            "exit 0",
        ).joinToString("\n")
        val record = try {
            exec(script, timeoutMs = 5_000).trimEnd().split('\t')
        } catch (e: CancellationException) {
            throw e
        } catch (e: NoRootException) {
            throw e
        } catch (_: Exception) {
            emptyList()
        }
        if (record.size == 3 && record[0].startsWith("/data/adb/") && '\n' !in record[0] &&
            record[1] in setOf(NATIVE_API, LEGACY_API)) {
            return ModuleEndpoint(record[0], record[1], record[2].toIntOrNull() ?: 0)
        }
        throw NoModuleException("已检查：\n" + CANDIDATES.joinToString("\n"))
    }

    /** Legacy endpoint is a migration bridge for an already-installed older module, never shipped in the new ZIP. */
    suspend fun api(vararg args: String, timeoutMs: Long = 20_000): String {
        val endpoint = moduleEndpoint()
        val command = args.firstOrNull()
        if (endpoint.isLegacy && command in setOf("app_policies_get", "app_policy_set") && endpoint.versionCode in 1..1402) {
            throw ApiException("当前模块版本不支持按应用设置策略，请升级配套模块")
        }
        val cmd = buildString {
            append("sh ").append(q("${endpoint.directory}/${endpoint.apiPath}"))
            for (a in args) append(' ').append(q(a))
        }
        return exec(cmd, timeoutMs)
    }
}
