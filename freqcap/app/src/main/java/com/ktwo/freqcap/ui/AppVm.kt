package com.ktwo.freqcap.ui

import android.app.Application
import android.os.SystemClock
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.ktwo.freqcap.data.Api
import com.ktwo.freqcap.data.AppEntry
import com.ktwo.freqcap.data.Clusters
import com.ktwo.freqcap.data.DsInfo
import com.ktwo.freqcap.data.EngineInfo
import com.ktwo.freqcap.data.FengchiAvailable
import com.ktwo.freqcap.data.FengchiGroup
import com.ktwo.freqcap.data.FengchiTunables
import com.ktwo.freqcap.data.Freshness
import com.ktwo.freqcap.data.GovList
import com.ktwo.freqcap.data.GovTunables
import com.ktwo.freqcap.data.ModuleProp
import com.ktwo.freqcap.data.Ota
import com.ktwo.freqcap.data.Shell
import com.ktwo.freqcap.BuildConfig
import com.ktwo.freqcap.data.Status
import com.ktwo.freqcap.data.StatusFreshness
import com.ktwo.freqcap.util.Fmt
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

enum class Phase { Loading, Ready, NoRoot, NoModule }

/** 全应用状态：外壳（状态轮询 / 版本 / Toast）+ 首页 + 配置页 + 应用页。 */
class AppVm(app: Application) : AndroidViewModel(app) {

    // ── 外壳 ─────────────────────────────────────────────────────────────
    private val _phase = MutableStateFlow(Phase.Loading)
    val phase: StateFlow<Phase> = _phase.asStateFlow()

    private val _diag = MutableStateFlow("")
    val diag: StateFlow<String> = _diag.asStateFlow()

    private val _status = MutableStateFlow<Status?>(null)
    val status: StateFlow<Status?> = _status.asStateFlow()

    /** 最近一次成功读取的时间（elapsedRealtime）；0 = 从未成功。 */
    @Volatile
    private var statusFetchedAt = 0L

    private val _statusFreshness = MutableStateFlow(Freshness.Unknown)
    val statusFreshness: StateFlow<Freshness> = _statusFreshness.asStateFlow()

    /** 距最近一次成功读取的秒数；新鲜时为 0。 */
    private val _statusAgeSec = MutableStateFlow(0L)
    val statusAgeSec: StateFlow<Long> = _statusAgeSec.asStateFlow()

    private fun markStatus(st: Status) {
        statusFetchedAt = SystemClock.elapsedRealtime()
        _status.value = st
        _statusFreshness.value = Freshness.Fresh
        _statusAgeSec.value = 0L
    }

    /** 读失败：12 秒内的失败仍算新鲜（容忍瞬时抖动），超窗转 Stale，从未成功则保持 Unknown。 */
    private fun markStatusFailure() {
        val at = statusFetchedAt
        if (at <= 0L) {
            _statusFreshness.value = Freshness.Unknown
            _statusAgeSec.value = 0L
            return
        }
        val now = SystemClock.elapsedRealtime()
        _statusAgeSec.value = (now - at) / 1000L
        _statusFreshness.value = StatusFreshness.of(now, at)
    }

    private val _prop = MutableStateFlow(ModuleProp())
    val prop: StateFlow<ModuleProp> = _prop.asStateFlow()

    private val _changelog = MutableStateFlow("")
    val changelog: StateFlow<String> = _changelog.asStateFlow()

    // ── 前台 / 应用检测 ──────────────────────────────────────────────────
    data class FgState(
        val pkg: String = "",
        val activity: String = "",
        val label: String = "",
        val scene: String = "",
        val source: String = "",
        val costMs: Long = 0,
        val screenOn: Boolean = true,
        val error: String = "",
        val at: String = "",
        /** 命中的是小窗/自由窗口任务。 */
        val isPip: Boolean = false,
        val displayId: Int = 0,
    )

    private val _fg = MutableStateFlow(FgState())
    val foreground: StateFlow<FgState> = _fg.asStateFlow()

    private val _detectOn = MutableStateFlow(true)
    val detectOn: StateFlow<Boolean> = _detectOn.asStateFlow()

    fun setDetectOn(on: Boolean) {
        _detectOn.value = on
        if (on) startDetectLoop() else detectJob?.cancel()
    }

    private var detectJob: Job? = null
    private val detectMutex = Mutex()

    /** 每 3 秒读一次系统前台窗口，判定命中哪条名单（与模块互斥由 Detect 内部保证）。 */
    fun startDetectLoop() {
        if (detectJob?.isActive == true) return
        detectJob = viewModelScope.launch {
            delay(300)   // 错峰：先让启动时的状态/配置请求跑完
            while (true) {
                var ok = false
                if (_detectOn.value && _phase.value == Phase.Ready) {
                    ok = runCatching { detectForeground() }.isSuccess
                }
                // Detect 只读 run/app_fg，每次都是一条 su 调用（fork root shell）。
                // 600ms 常驻轮询在「模块未安装 / app_fg 缺失」时会变成每秒 1.6 次
                // su fork，耗电且挤压 root 通道。成功读到时 1s，失败/熄屏 3s。
                val screenOn = _fg.value.screenOn
                delay(if (ok && screenOn) 1000 else 3000)
            }
        }
    }

    /** 退到后台时停掉检测（同时让互斥锁失效，模块恢复自己的检测）。 */
    fun stopDetect() {
        detectJob?.cancel()
        detectJob = null
        // app_fg 由独立守护 fgd 维护，App 退到后台不再删除它
    }

    /** 立即检测一次（前台检测卡的「刷新」按钮）。 */
    fun detectNow() {
        viewModelScope.launch { detectForeground() }
    }

    suspend fun detectForeground(): FgState = detectMutex.withLock {
        val fg = runCatching { com.ktwo.freqcap.data.Detect.foreground() }
        val v = fg.getOrNull()
        val state = if (v == null) {
            FgState(error = "无法读取前台窗口", at = Fmt.hhmm())
        } else if (v.isHome) {
            FgState(
                pkg = "",
                label = "桌面 / 系统界面",
                scene = "未命中",
                source = v.source,
                costMs = v.costMs,
                screenOn = v.screenOn,
                at = Fmt.hhmm(),
                isPip = v.isPip,
                displayId = v.displayId,
            )
        } else {
            FgState(
                pkg = v.pkg,
                activity = v.activity,
                label = labelOf(v.pkg),
                scene = sceneOf(v.pkg),
                source = v.source,
                costMs = v.costMs,
                screenOn = v.screenOn,
                at = Fmt.hhmm(),
                isPip = v.isPip,
                displayId = v.displayId,
            )
        }
        _fg.value = state
        return state
    }

    /** 名单是否已加载（未加载时不能断言「未命中」）。 */
    val listsReady: Boolean
        get() = _listsLoaded

    @Volatile
    private var _listsLoaded = false

    /**
     * 包名 → 命中分类。**与模块判定保持一致**：
     *  - 基础限频：模块只认游戏名单（场景开关关闭），所以这里也只判「游戏 / 非游戏」
     *  - 进阶限频：完整匹配 游戏 → 6 类场景 → 未命中
     */
    /**
     * 限频模式判定：只认配置里的 LIMIT_MODE（WebUI 与 App 共用同一事实源）。
     * 不能再用 AUX/SCENE 组合推导——进阶模式下关掉其中任一开关仍然是进阶。
     */
    fun advancedMode(): Boolean = confOf("LIMIT_MODE") != "basic"

    /**
     * 前台包归类：游戏与场景化日用共用一套判定。
     *
     * 判定顺序固定为「游戏 → 场景」，与模块侧一致（游戏命中即接管，
     * 场景封顶不再参与）；两种模式下的归类结果相同，差别只在
     * [sceneActive] —— 基础模式不启用场景化限频。
     */
    fun sceneOf(pkg: String): String {
        if (pkg.isEmpty()) return ""
        if (_games.value.contains(pkg)) return "游戏"
        if (!_listsLoaded) return "待判定"
        val map = linkedMapOf(
            "media" to "视频", "music" to "音乐", "social" to "社交",
            "reading" to "阅读", "navigation" to "导航", "camera" to "相机",
        )
        for ((k, name) in map) {
            val list = (_scenePkgs.value[k] ?: "").split(' ')
            if (list.contains(pkg)) return name
        }
        return if (advancedMode()) "未命中" else "非游戏"
    }

    /** 该归类在当前模式下是否真的参与限频。 */
    fun sceneActive(kind: String): Boolean {
        if (kind.isEmpty() || kind == "待判定") return false
        if (kind == "游戏") return true
        if (kind == "未命中" || kind == "非游戏") return false
        return advancedMode()
    }

    /** 应用检测汇总：已安装 / 名单命中 / 未命中。 */
    data class AppStats(val total: Int, val hit: Int, val miss: Int)

    val appStats: AppStats
        get() {
            val apps = _apps.value
            if (apps.isEmpty() || !_listsLoaded) return AppStats(0, 0, 0)
            // 注意：基础模式下未命中会返回「非游戏」，不能拿 "!= 未命中" 判命中，
            // 否则会把所有应用都算成命中（曾经出现「命中 527」的假数据）
            val HIT = setOf("游戏", "视频", "音乐", "社交", "阅读", "导航", "相机")
            var hit = 0
            for (a in apps) if (sceneOf(a.pkg) in HIT) hit++
            return AppStats(apps.size, hit, apps.size - hit)
        }

    private val _toast = MutableStateFlow<String?>(null)
    val toast: StateFlow<String?> = _toast.asStateFlow()

    private val _busy = MutableStateFlow(false)
    val busy: StateFlow<Boolean> = _busy.asStateFlow()

    private var lastToastMsg: String = ""
    private var lastToastAt: Long = 0L

    fun toast(msg: String) {
        val now = System.currentTimeMillis()
        // 同一文案 5 秒内不重复弹（3 秒轮询失败时否则会连环弹）
        if (msg == lastToastMsg && now - lastToastAt < 5000L) return
        lastToastMsg = msg
        lastToastAt = now
        _toast.value = msg
        viewModelScope.launch {
            delay(2200)
            if (_toast.value == msg) _toast.value = null
        }
    }

    fun clearToast() {
        _toast.value = null
    }

    /** 脏值派生读的可观察版本号：让 Compose 在编辑时能重组（不依赖各页面是否收集 Flow）。 */
    private val tick = androidx.compose.runtime.mutableIntStateOf(0)

    private fun bump() {
        tick.intValue++
    }

    private var pollJob: Job? = null
    private val statusMutex = Mutex()

    /** 失败后重试：清缓存重新探测。 */
    fun retry() {
        Shell.reset()
        _phase.value = Phase.Loading
        _diag.value = ""
        start()
    }

    fun start() {
        if (_phase.value == Phase.Ready) return
        viewModelScope.launch {
            try {
                Shell.moduleDir()
                _phase.value = Phase.Ready
            } catch (e: Shell.NoModuleException) {
                _diag.value = e.diag
                _phase.value = Phase.NoModule
                return@launch
            } catch (e: Exception) {
                _phase.value = Phase.NoRoot
                return@launch
            }
            loadAbout()
            loadConfigPage()
            reloadEngine()
            startPolling()
            if (com.ktwo.freqcap.ui.AppSettings.swForegroundDetect) startDetectLoop()
            if (com.ktwo.freqcap.ui.AppSettings.swAutoRefresh) setAutoRefresh(true) else setAutoRefresh(false)
            // 名单稍后加载：先让状态/配置请求跑完，避免启动瞬间挤满 root 调用
            viewModelScope.launch {
                delay(3000)
                loadGames()
            }
            viewModelScope.launch {
                delay(3600)
                loadScene()
            }
            viewModelScope.launch {
                delay(1200)
                refreshHome(manual = false)
            }
        }
    }

    /** 顶栏状态轮询（1 秒）：场景/游戏态切换要跟上前台变化。 */
    fun startPolling() {
        if (pollJob?.isActive == true) return
        // 回到前台先按时间判一次：后台期间的旧状态不能继续显示为“实时”
        markStatusFailure()
        pollJob = viewModelScope.launch {
            while (true) {
                refreshStatusOnce()
                delay(1000)
            }
        }
    }

    fun stopPolling() {
        pollJob?.cancel()
        pollJob = null
    }

    private suspend fun refreshStatusOnce() {
        statusMutex.withLock {
            runCatching { Api.status() }
                .onSuccess { markStatus(it) }
                .onFailure { markStatusFailure() }
        }
    }

    private fun loadAbout() {
        viewModelScope.launch {
            runCatching { Api.about() }.onSuccess {
                _prop.value = it.prop
                _changelog.value = it.changelog
            }
        }
    }

    fun restartDaemon(onDone: (() -> Unit)? = null) {
        if (_busy.value) return
        viewModelScope.launch {
            _busy.value = true
            val ok = runCatching { Api.restart() }.isSuccess
            _busy.value = false
            if (ok) {
                toast("已发送重启，约 3 秒后生效")
                delay(3500)
                refreshStatusOnce()
                reloadEngine()
                refreshHome(manual = false)
                onDone?.invoke()
            } else {
                toast("重启失败")
            }
        }
    }

    // ── 运行引擎（bin = C++ 二进制 / sh = 脚本）────────────────────────────
    private val _engine = MutableStateFlow(EngineInfo())
    val engine: StateFlow<EngineInfo> = _engine.asStateFlow()

    private val _engineBusy = MutableStateFlow(false)
    val engineBusy: StateFlow<Boolean> = _engineBusy.asStateFlow()

    fun reloadEngine() {
        viewModelScope.launch {
            runCatching { Api.engineGet() }.onSuccess { _engine.value = it }
        }
    }

    /**
     * 切换引擎：后端 engine_set 内部会「停旧起新」，两套引擎各自走 cleanup
     * 还原频率与节点权限，耗时约 5~15 秒。这里轮询到 running 变成目标值。
     */
    fun setEngine(target: String) {
        if (_engineBusy.value) return
        val cur = _engine.value
        if (!cur.has(target)) {
            toast("该引擎文件缺失，无法切换")
            return
        }
        if (cur.engine == target && cur.alive) return
        // 记录切换前的实际运行引擎：running 为空时退回配置值
        val previous = cur.running.ifEmpty { cur.engine }
        viewModelScope.launch {
            _engineBusy.value = true
            _engine.value = cur.copy(engine = target)
            val ok = runCatching { Api.engineSet(target) }.isSuccess
            if (!ok) {
                val rolled = if (previous != target) rollbackEngine(previous) else false
                _engineBusy.value = false
                reloadEngine()
                toast(
                    if (rolled) "切换失败，已回滚到${engineLabel(previous)}引擎"
                    else "切换失败"
                )
                return@launch
            }
            // 等新引擎把 run/status 写出来（最长 20 秒）
            val label = engineLabel(target)
            var settled = false
            for (i in 0 until 20) {
                delay(1000)
                val info = runCatching { Api.engineGet() }.getOrNull()
                if (info != null) {
                    _engine.value = info
                    if (info.running == target && info.alive) { settled = true; break }
                }
            }
            if (!settled) {
                // 超时：尝试切回原引擎，只回滚一次
                val rolled = if (previous != target) rollbackEngine(previous) else false
                _engineBusy.value = false
                reloadEngine()
                refreshStatusOnce()
                toast(
                    if (rolled) "切换超时，已回滚到${engineLabel(previous)}引擎"
                    else "切换超时，回滚失败，请手动选择"
                )
                return@launch
            }
            _engineBusy.value = false
            refreshStatusOnce()
            toast("已切换到$label 引擎")
        }
    }

    /** 回滚到切换前引擎；最多等 10 秒确认 running，失败返回 false。 */
    private suspend fun rollbackEngine(previous: String): Boolean {
        if (previous.isEmpty()) return false
        if (!runCatching { Api.engineSet(previous) }.isSuccess) return false
        for (i in 0 until 10) {
            delay(1000)
            val info = runCatching { Api.engineGet() }.getOrNull() ?: continue
            _engine.value = info
            if (info.running == previous && info.alive) return true
        }
        return false
    }

    fun engineLabel(e: String): String = if (e == "sh") "脚本" else "二进制"

    // ── 首页 ─────────────────────────────────────────────────────────────
    private val _logText = MutableStateFlow("")
    val logText: StateFlow<String> = _logText.asStateFlow()

    private val _logLines = MutableStateFlow(200)
    val logLines: StateFlow<Int> = _logLines.asStateFlow()

    private val _autoRefresh = MutableStateFlow(true)
    val autoRefresh: StateFlow<Boolean> = _autoRefresh.asStateFlow()

    private val _lastRefresh = MutableStateFlow("")
    val lastRefresh: StateFlow<String> = _lastRefresh.asStateFlow()

    private val _homeLoading = MutableStateFlow(true)
    val homeLoading: StateFlow<Boolean> = _homeLoading.asStateFlow()

    private var homeJob: Job? = null
    private var tickForLog = 0
    @Volatile private var consecutiveReadFails = 0

    @Volatile
    private var homeRefreshing = false

    fun refreshHome(manual: Boolean) {
        if (homeRefreshing && !manual) return
        if (homeRefreshing) return
        homeRefreshing = true
        viewModelScope.launch {
            try {
                val ok = runCatching {
                    // 合并读取：一次 su 拿 status + log；失败时降级为两条独立调用
                    val (st, log) = runCatching { Api.statusAndLog(_logLines.value) }
                        .getOrElse { Api.status() to Api.log(_logLines.value) }
                    markStatus(st)
                    _logText.value = log
                    _lastRefresh.value = Fmt.hhmm()
                }.isSuccess
                _homeLoading.value = false
                if (ok) consecutiveReadFails = 0
                else {
                    markStatusFailure()
                    if (manual) {
                        consecutiveReadFails++
                        if (consecutiveReadFails >= 2) {
                            toast("读取状态失败")
                            consecutiveReadFails = 0
                        }
                    }
                }
            } finally {
                homeRefreshing = false
            }
        }
    }

    fun setLogLines(n: Int) {
        _logLines.value = n
        refreshHome(manual = false)
    }

    fun setAutoRefresh(on: Boolean) {
        _autoRefresh.value = on
        homeJob?.cancel()
        homeJob = null
        if (on) {
            homeJob = viewModelScope.launch {
                while (true) {
                    if (_phase.value == Phase.Ready) {
                        val ok = runCatching {
                            // 行数多时日志文本很大，降频读，避免每 3 秒搬几百 KB
                            val every = if (_logLines.value >= 500) 2 else 1
                            val needLog = tickForLog % every == 0
                            if (needLog) {
                                val (st, log) = runCatching { Api.statusAndLog(_logLines.value) }
                                    .getOrElse { Api.status() to Api.log(_logLines.value) }
                                markStatus(st)
                                _logText.value = log
                            } else {
                                markStatus(Api.status())
                            }
                            tickForLog++
                            _lastRefresh.value = Fmt.hhmm()
                        }.isSuccess
                        if (ok) {
                            consecutiveReadFails = 0
                        } else {
                            markStatusFailure()
                            consecutiveReadFails++
                            // 瞬时失败不打扰：连续 3 次（约 15 秒）才提示，避免每隔几秒弹一次
                            if (consecutiveReadFails >= 3) {
                                toast("读取状态失败")
                                consecutiveReadFails = 0
                            }
                        }
                    }
                    delay(5000)
                }
            }
        }
    }

    // ── 配置页 ───────────────────────────────────────────────────────────
    private val _conf = MutableStateFlow<Map<String, String>>(emptyMap())
    val conf: StateFlow<Map<String, String>> = _conf.asStateFlow()

    private val _orig = MutableStateFlow<Map<String, String>>(emptyMap())
    val orig: StateFlow<Map<String, String>> = _orig.asStateFlow()

    private val _clusters = MutableStateFlow<Clusters?>(null)
    val clusters: StateFlow<Clusters?> = _clusters.asStateFlow()

    private val _govList = MutableStateFlow<GovList?>(null)
    val govList: StateFlow<GovList?> = _govList.asStateFlow()

    // ── 云更新 ───────────────────────────────────────────────────────────
    private val _ota = MutableStateFlow<Ota.Info?>(null)
    val otaInfo: StateFlow<Ota.Info?> = _ota.asStateFlow()
    private val _otaBusy = MutableStateFlow(false)
    val otaBusy: StateFlow<Boolean> = _otaBusy.asStateFlow()
    private val _otaMsg = MutableStateFlow("")
    val otaMsg: StateFlow<String> = _otaMsg.asStateFlow()

    private val _modOta = MutableStateFlow<Ota.Info?>(null)
    val modOta: StateFlow<Ota.Info?> = _modOta.asStateFlow()
    private val _modOtaMsg = MutableStateFlow("")
    val modOtaMsg: StateFlow<String> = _modOtaMsg.asStateFlow()

    private val _dsInfo = MutableStateFlow<DsInfo?>(null)
    val dsInfo: StateFlow<DsInfo?> = _dsInfo.asStateFlow()

    private val _govTunables = MutableStateFlow<GovTunables?>(null)
    val govTunables: StateFlow<GovTunables?> = _govTunables.asStateFlow()

    private val _fengchiAvail = MutableStateFlow<FengchiAvailable?>(null)
    val fengchiAvailable: StateFlow<FengchiAvailable?> = _fengchiAvail.asStateFlow()

    private val _fengchiGroups = MutableStateFlow<List<FengchiGroup>>(emptyList())
    val fengchiGroups: StateFlow<List<FengchiGroup>> = _fengchiGroups.asStateFlow()

    private val _configLoading = MutableStateFlow(true)
    val configLoading: StateFlow<Boolean> = _configLoading.asStateFlow()

    private val _saving = MutableStateFlow(false)
    val saving: StateFlow<Boolean> = _saving.asStateFlow()

    private val _bakAvailable = MutableStateFlow(false)
    val bakAvailable: StateFlow<Boolean> = _bakAvailable.asStateFlow()

    private val _bakHint = MutableStateFlow("")
    val bakHint: StateFlow<String> = _bakHint.asStateFlow()

    /** 已保存配置的读取（已 trim）。 */
    fun confOf(key: String, default: String = ""): String {
        tick.intValue
        return (_conf.value[key] ?: default).trim()
    }

    fun confInt(key: String, default: Int): Int = confOf(key).toIntOrNull() ?: default

    /** 当前编辑值（未保存时是编辑值）。 */
    fun confEdit(key: String, default: String = ""): String {
        tick.intValue
        return _conf.value[key] ?: default
    }

    fun setConf(key: String, value: String) {
        _conf.value = _conf.value.toMutableMap().apply { put(key, value) }
        bump()
    }

    /** 脏键集合（比较前 trim）。 */
    val dirtyKeys: Set<String>
        get() {
            tick.intValue
            val cur = _conf.value
            val base = _orig.value
            val out = LinkedHashSet<String>()
            for ((k, v) in cur) {
                if (v.trim() != (base[k] ?: "").trim()) out.add(k)
            }
            return out
        }

    fun revertAll() {
        _conf.value = _orig.value
        bump()
    }

    @Volatile
    private var configLoadingJob: Job? = null

    fun loadConfigPage() {
        if (configLoadingJob?.isActive == true) return
        configLoadingJob = viewModelScope.launch {
            _configLoading.value = true
            val ok = runCatching {
                val (conf, cl, feng) = Api.configPage()
                _conf.value = conf
                _orig.value = conf
                _clusters.value = cl
                _fengchiAvail.value = feng
                _govList.value = runCatching { Api.governors() }.getOrNull()
            }.isSuccess
            if (!ok) {
                // 首次失败多为瞬时拥挤（应用列表/图标仍在取），稍后自动重试一次
                delay(1200)
                val retry = runCatching {
                    val (conf2, cl2, feng2) = Api.configPage()
                    _conf.value = conf2
                    _orig.value = conf2
                    _clusters.value = cl2
                    _fengchiAvail.value = feng2
                }.isSuccess
                if (!retry) toast("读取配置失败")
            }
            _configLoading.value = false
            reloadGovTunables(confOf("CPU_GOVERNOR"))
            reloadDs()
            _bakAvailable.value = runCatching { Api.confBak() }.getOrDefault(false)
            if (!_bakAvailable.value && _bakHint.value.isEmpty()) {
                _bakHint.value = "当前没有 powerd.conf.bak（未升级过或已经还原过）"
            }
            reloadFengchi()
        }
    }

    /**
     * 写入顺序：后端 conf_set 对 AUX_UP/AUX_DOWN 做交叉校验，
     * 直接按任意顺序逐条写会互相打架，所以先垫一个安全 down 再写 up。
     */
    private fun orderForAux(keys: List<String>): List<String> {
        val hasUp = keys.contains("AUX_UP")
        val hasDown = keys.contains("AUX_DOWN")
        if (!hasUp && !hasDown) return keys
        val up = _conf.value["AUX_UP"]?.trim()?.toIntOrNull() ?: 70
        val down = _conf.value["AUX_DOWN"]?.trim()?.toIntOrNull() ?: 45
        val rest = keys.filterNot { it == "AUX_UP" || it == "AUX_DOWN" }
        val out = ArrayList<String>(keys.size + 1)
        out.addAll(rest)
        if (hasUp) {
            // 先把 down 压到 up 之下（取当前值或 up-5 的较小者），保证 up 能写进去
            val safe = minOf(down, (up - 5).coerceAtLeast(10))
            out.add("AUX_DOWN")
            _conf.value = _conf.value.toMutableMap().apply { put("AUX_DOWN", safe.toString()) }
            out.add("AUX_UP")
            if (hasDown) out.add("AUX_DOWN")
        } else {
            out.add("AUX_DOWN")
        }
        return out.distinct()
    }

    /**
     * 限频模式切换：
     *  - 基础限频：关掉场景化与辅助调速器，只留 CPU/GPU 封顶 + 游戏接管
     *  - 进阶限频：恢复场景化与辅助调速器（保留用户原来的值）
     */
    fun applyLimitMode(mode: Int) {
        viewModelScope.launch {
            val basic = (mode == 0)
            val edits = linkedMapOf<String, String>()
            // 模式本身写进配置，WebUI 与 App 读到同一份值
            edits["LIMIT_MODE"] = if (basic) "basic" else "advanced"
            // 脚本引擎自己会按 LIMIT_MODE 强制这两个开关（validate_config 里做的），
            // 这里再写一遍会把它覆盖回去、还可能覆盖用户手改的值，所以只在二进制引擎下写。
            if (_engine.value.engine != "sh") {
                if (basic) {
                    edits["SCENE_ENABLED"] = "0"
                    edits["AUX_ENABLED"] = "0"
                } else {
                    // 进阶：恢复默认开启，用户可在进阶页自行关闭任一开关
                    edits["SCENE_ENABLED"] = "1"
                    edits["AUX_ENABLED"] = "1"
                }
            }
            var failed: String? = null
            for ((k, v) in edits) {
                val r = runCatching { Api.confSet(k, v) }
                if (r.isFailure) {
                    failed = r.exceptionOrNull()?.message
                    break
                }
            }
            if (failed == null) {
                val actual = runCatching { Api.confGet() }.getOrNull()
                if (actual == null) {
                    toast("已写入，但回读失败，请刷新确认")
                    return@launch
                }
                _conf.value = actual
                _orig.value = actual
                bump()
                val savedMode = actual["LIMIT_MODE"]?.trim()
                if (savedMode != edits["LIMIT_MODE"]) {
                    toast("模式未按预期保存（实际 ${savedMode ?: "空"}）")
                    return@launch
                }
                toast(if (basic) "已切到基础限频，重启守护后生效" else "已切到进阶限频，重启守护后生效")
                restartDaemon()
            } else {
                toast("切换失败：$failed")
            }
        }
    }

    /** 提交前的本地钳制：范围与互斥关系，减少后端整批失败。 */
    private fun clampBeforeSave() {
        val ranges: Map<String, IntRange> = mapOf(
            "INTERVAL" to 2..60,
            "GAME_EXIT_GRACE_SEC" to 5..300,
            "CPU_PCT_BIG" to 1..100, "CPU_PCT_MID2" to 1..100,
            "CPU_PCT_MID" to 1..100, "CPU_PCT_LITTLE" to 1..100,
            "GPU_PCT" to 1..100,
            "AUX_UP" to 30..100, "AUX_DOWN" to 10..90, "AUX_FLOOR" to 20..100,
            "FAS_TARGET_FPS" to 30..165, "FAS_MARGIN_FPS" to 0..10, "FAS_TEMP_C" to 60..95,
            "SCENE_STATIC_PCT" to 5..100, "SCENE_MEDIA_PCT" to 20..100,
            "SCENE_MUSIC_PCT" to 20..100, "SCENE_SOCIAL_PCT" to 20..100,
            "SCENE_READING_PCT" to 20..100, "SCENE_NAV_PCT" to 20..100,
            "SCENE_CAMERA_PCT" to 20..100,
            "SCENE_MIN_DWELL_SEC" to 0..600, "SCENE_BIG_OFFSET" to 0..40, "TOP_SHAVE" to 0..5,
        )
        val cur = _conf.value.toMutableMap()
        for ((k, r) in ranges) {
            val raw = cur[k] ?: continue
            val v = raw.trim().toIntOrNull() ?: continue
            cur[k] = v.coerceIn(r.first, r.last).toString()
        }
        // AUX 上下限必须 up > down
        val up = cur["AUX_UP"]?.trim()?.toIntOrNull()
        val down = cur["AUX_DOWN"]?.trim()?.toIntOrNull()
        if (up != null && down != null && up <= down) {
            cur["AUX_DOWN"] = (up - 5).coerceIn(10, 90).toString()
        }
        _conf.value = cur
    }

    fun saveConf() {
        if (_saving.value) return
        if (dirtyKeys.isEmpty()) {
            toast("没有改动")
            return
        }
        // 先钳制，再按钳制后的结果计算要写入的键（避免把越界值直接发给后端）
        clampBeforeSave()
        val keys = dirtyKeys.toList()
        if (keys.isEmpty()) {
            toast("没有改动")
            return
        }
        val dirtyKeysBefore = keys.size
        viewModelScope.launch {
            _saving.value = true
            var failed: String? = null
            // AUX 上下限有交叉校验：先写一个安全 down，再写 up，最后写目标 down
            val ordered = orderForAux(keys)
            for (k in ordered) {
                val r = runCatching { Api.confSet(k, _conf.value[k] ?: "") }
                if (r.isFailure) {
                    failed = r.exceptionOrNull()?.message ?: "未知错误"
                    break
                }
            }
            if (failed == null) {
                val submitted = ordered.associateWith { _conf.value[it] ?: "" }
                val adjusted = runCatching { reconcileConf(submitted) }
                if (adjusted.isSuccess) {
                    val diff = adjusted.getOrThrow()
                    toast(
                        if (diff.isEmpty()) "已保存 ${dirtyKeysBefore} 项，重启守护生效"
                        else "已保存，后端调整 ${diff.size} 项：${diff.take(3).joinToString("，")}" +
                            if (diff.size > 3) "…" else ""
                    )
                } else {
                    // 写入已下发，但没有拿到可信回读：保留脏标记，不冒充成功
                    toast("已写入 ${dirtyKeysBefore} 项，但回读失败，请刷新确认")
                }
                _clusters.value = runCatching { Api.clusters() }.getOrNull()
            } else {
                toast("保存失败：$failed")
            }
            _saving.value = false
        }
    }

    /**
     * 以后端 conf_get 为准更新界面，并返回被后端调整过的键值（用于提示）。
     * 读取失败会抛出，由调用方决定是否保留脏标记。
     */
    private suspend fun reconcileConf(submitted: Map<String, String>): List<String> {
        val actual = Api.confGet()
        val changed = ArrayList<String>()
        for ((k, v) in submitted) {
            val now = actual[k]?.trim() ?: ""
            if (now != v.trim()) changed.add("$k=${now.ifEmpty { "空" }}")
        }
        _conf.value = actual
        _orig.value = actual
        bump()
        return changed
    }

    // 调速器内核参数
    private val _govEdits = MutableStateFlow<Map<String, Long>>(emptyMap())
    val govEdits: StateFlow<Map<String, Long>> = _govEdits.asStateFlow()

    fun govValueOf(policy: String, name: String, original: Long): Long =
        _govEdits.value["$policy/$name"] ?: original

    fun setGovParam(policy: String, name: String, value: Long) {
        _govEdits.value = _govEdits.value.toMutableMap().apply { put("$policy/$name", value) }
        bump()
    }

    val govDirtyCount: Int
        get() {
            tick.intValue
            val tun = _govTunables.value ?: return 0
            val edits = _govEdits.value
            var n = 0
            for (g in tun.groups) for (p in g.params) {
                val cur = edits["${g.policy}/${p.name}"]
                if (cur != null && cur.toString() != p.value.trim()) n++
            }
            return n
        }

    fun discardGovEdits() {
        _govEdits.value = emptyMap()
        bump()
    }

    /** 检查 APP 更新（后台线程做网络） */
    fun checkUpdate() {
        if (_otaBusy.value) return
        viewModelScope.launch {
            _otaBusy.value = true
            _otaMsg.value = "检查中…"
            val r = runCatching {
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                    Ota.check(code = BuildConfig.VERSION_CODE)
                }
            }
            _otaBusy.value = false
            val info = r.getOrNull()
            if (info == null) {
                _ota.value = null
                _otaMsg.value = "检查失败（网络或服务器不可达）"
                return@launch
            }
            if (!info.hasUpdate) {
                _ota.value = info
                _otaMsg.value = "已是最新版本（" + BuildConfig.VERSION_NAME + "）"
                return@launch
            }
            _ota.value = info
            _otaMsg.value = "发现新版本 " + info.versionName
        }
    }

    /** 检查模块更新（模块 versionCode 与 OTA 比较） */
    fun checkModuleUpdate() {
        if (_otaBusy.value) return
        viewModelScope.launch {
            _otaBusy.value = true
            _modOtaMsg.value = "检查中…"
            val cur = _prop.value.versionCode.toIntOrNull() ?: 0
            val r = runCatching {
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                    Ota.check(project = "freqcap", code = cur)
                }
            }
            _otaBusy.value = false
            val info = r.getOrNull()
            if (info == null) {
                _modOta.value = null
                _modOtaMsg.value = "检查失败（网络或服务器不可达）"
                return@launch
            }
            _modOta.value = info
            _modOtaMsg.value = if (info.hasUpdate) {
                "发现新版本 " + info.versionName + "（" + info.versionCode + "）"
            } else {
                "已是最新（v" + info.versionName.trim().removePrefix("v") + "）"
            }
        }
    }

    /** 用浏览器/下载器打开模块包地址（zip 不能直接安装） */
    fun openModuleZip() {
        val info = _modOta.value ?: return
        if (info.url.isEmpty()) return
        val app = getApplication<Application>()
        runCatching {
            val i = android.content.Intent(android.content.Intent.ACTION_VIEW, android.net.Uri.parse(info.url))
            i.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)
            app.startActivity(i)
        }
    }

    /** 下载并拉起安装器 */
    fun downloadAndInstall() {
        val info = _ota.value ?: return
        if (_otaBusy.value || info.url.isEmpty()) return
        viewModelScope.launch {
            _otaBusy.value = true
            _otaMsg.value = "下载中…"
            val dir = java.io.File(getApplication<Application>().cacheDir, "updates")
            val dest = java.io.File(dir, "freqcap-" + info.versionName + ".apk")
            val r = runCatching {
                // 重试 + 断点续传 + md5/大小校验都在 Ota.download 里做
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                    Ota.download(
                        info.url, dest,
                        expectedMd5 = info.md5,
                        expectedSize = info.size,
                    ) { pct -> _otaMsg.value = "下载中 $pct%" }
                }
            }
            _otaBusy.value = false
            val file = r.getOrNull()
            if (file == null) {
                _otaMsg.value = "下载失败：" + (r.exceptionOrNull()?.message ?: "")
                return@launch
            }
            _otaMsg.value = "下载完成，正在安装…"
            // 优先 root 静默安装（模块环境本来就有 root，不用用户点确认）；
            // 失败再退回系统安装器（需要 manifest 里的 REQUEST_INSTALL_PACKAGES）。
            val silent = runCatching {
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                    installApkSilently(file)
                }
            }.getOrDefault(false)
            if (silent) {
                _otaMsg.value = "已静默安装，请重启应用生效"
                toast("已更新到 " + info.versionName + "，重启应用生效")
                return@launch
            }
            runCatching { installApk(getApplication(), file) }
                .onFailure { _otaMsg.value = "无法拉起安装器：" + (it.message ?: "") }
        }
    }

    /**
     * 用 root 直接 pm install。APP 的私有 cache 目录 root 能读，
     * 但 SELinux 有时会拦，所以先复制到 /data/local/tmp 再从那里装。
     */
    private suspend fun installApkSilently(file: java.io.File): Boolean {
        val tmp = "/data/local/tmp/freqcap-update.apk"
        val cmd = "cp -f '${file.absolutePath}' $tmp && chmod 644 $tmp && " +
            "pm install -r -d $tmp; rc=\$?; rm -f $tmp; echo RC=\$rc"
        val out = runCatching { Shell.moduleShell(cmd) }.getOrNull() ?: return false
        return out.contains("Success") || out.contains("RC=0")
    }

    private fun installApk(app: Application, file: java.io.File) {
        val uri = androidx.core.content.FileProvider.getUriForFile(
            app, app.packageName + ".fileprovider", file,
        )
        val i = android.content.Intent(android.content.Intent.ACTION_VIEW).apply {
            setDataAndType(uri, "application/vnd.android.package-archive")
            addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION)
            addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        app.startActivity(i)
    }

    fun reloadDs() {
        viewModelScope.launch {
            _dsInfo.value = runCatching { Api.dsGet() }.getOrNull()
        }
    }

    fun setDsEnabled(on: Boolean) {
        viewModelScope.launch {
            val r = runCatching { Api.dsSet("enable", if (on) "1" else "0") }
            if (r.isFailure) { toast("设置失败"); return@launch }
            reloadDs()
        }
    }

    /** 深度睡眠名单：逐条增删（key = white / push） */
    fun dsAdd(key: String, pkg: String) {
        viewModelScope.launch {
            val r = runCatching { Api.dsAdd(key, pkg) }
            if (r.isFailure) { toast("添加失败"); return@launch }
            reloadDs()
        }
    }

    fun dsDel(key: String, pkg: String) {
        viewModelScope.launch {
            val r = runCatching { Api.dsDel(key, pkg) }
            if (r.isFailure) { toast("删除失败"); return@launch }
            reloadDs()
        }
    }

    fun reloadGovTunables(governor: String) {
        viewModelScope.launch {
            val t = runCatching { Api.govTunables(governor) }.getOrNull()
            _govTunables.value = t
            _govEdits.value = emptyMap()
            bump()
        }
    }

    fun saveGovEdits() {
        val tun = _govTunables.value ?: return
        val edits = _govEdits.value
        val todo = ArrayList<Triple<String, String, Long>>()
        for (g in tun.groups) for (p in g.params) {
            val cur = edits["${g.policy}/${p.name}"] ?: continue
            if (cur.toString() != p.value.trim()) todo.add(Triple(g.policy, p.name, cur))
        }
        if (todo.isEmpty()) {
            toast("没有改动")
            return
        }
        viewModelScope.launch {
            var failed: String? = null
            for ((policy, name, v) in todo) {
                val r = runCatching { Api.govSet(policy, name, v.toString()) }
                if (r.isFailure) {
                    failed = r.exceptionOrNull()?.message ?: "未知错误"
                    break
                }
            }
            if (failed == null) {
                toast("已写入 ${todo.size} 项参数并保存到配置")
                reloadGovTunables(confOf("CPU_GOVERNOR"))
            } else {
                toast("保存失败：$failed")
            }
        }
    }

    // 风驰参数
    private val _fengchiEdits = MutableStateFlow<Map<String, String>>(emptyMap())
    val fengchiEdits: StateFlow<Map<String, String>> = _fengchiEdits.asStateFlow()

    fun fengchiValueOf(p: com.ktwo.freqcap.data.FengchiParam): String {
        tick.intValue
        return _fengchiEdits.value[p.id] ?: p.value
    }

    fun setFengchiParam(id: String, value: String) {
        _fengchiEdits.value = _fengchiEdits.value.toMutableMap().apply { put(id, value) }
        bump()
    }

    val fengchiDirtyCount: Int
        get() {
            tick.intValue
            val edits = _fengchiEdits.value
            var n = 0
            for (g in _fengchiGroups.value) for (p in g.params) {
                val cur = edits[p.id]
                if (cur != null && cur != p.value) n++
            }
            return n
        }

    fun reloadFengchi() {
        viewModelScope.launch {
            val t = runCatching { Api.fengchiTunables() }
            if (t.isFailure) {
                toast("读取风驰参数失败")
                return@launch
            }
            val parsed: FengchiTunables = t.getOrThrow()
            _fengchiGroups.value = parsed.groups
            _fengchiEdits.value = emptyMap()
            bump()
        }
    }

    fun saveFengchiEdits() {
        val edits = _fengchiEdits.value
        val todo = ArrayList<com.ktwo.freqcap.data.FengchiParam>()
        for (g in _fengchiGroups.value) for (p in g.params) {
            val cur = edits[p.id] ?: continue
            if (cur != p.value) todo.add(p)
        }
        if (todo.isEmpty()) {
            toast("没有改动")
            return
        }
        viewModelScope.launch {
            var failed: String? = null
            var n = 0
            for (p in todo) {
                val v = edits[p.id] ?: ""
                val r = runCatching { Api.fengchiSet(p.scope, p.policy, p.gov, p.name, v) }
                if (r.isFailure) {
                    failed = r.exceptionOrNull()?.message ?: "未知错误"
                    break
                }
                n++
            }
            if (failed == null) {
                toast("已写入 $n 项风驰参数")
                // 把已写入的值固化到本地快照，避免输入框回跳旧值
                _fengchiGroups.value = _fengchiGroups.value.map { g ->
                    g.copy(params = g.params.map { p ->
                        val nv = edits[p.id]
                        if (nv != null && todo.any { it.id == p.id }) p.copy(value = nv) else p
                    })
                }
                _fengchiEdits.value = emptyMap()
                bump()
            } else {
                toast("保存失败：$failed")
            }
        }
    }

    /** 配置备份还原：确认后调用。 */
    fun restoreFromBackup(onDone: () -> Unit) {
        viewModelScope.launch {
            _bakHint.value = "正在还原…"
            val r = runCatching { Api.confRestore() }
            if (r.isFailure) {
                _bakHint.value = "还原失败：${r.exceptionOrNull()?.message ?: ""}"
                return@launch
            }
            _bakHint.value = "已还原，正在重启守护进程…"
            val restarted = runCatching { Api.restart() }.isSuccess
            delay(800)
            loadConfigPage()
            _bakAvailable.value = runCatching { Api.confBak() }.getOrDefault(false)
            _bakHint.value = if (restarted) "" else "已还原，但重启守护失败，请手动重试"
            if (restarted) toast("已发送重启，约 3 秒后生效")
            onDone()
        }
    }

    // ── 应用页 ───────────────────────────────────────────────────────────
    private val _games = MutableStateFlow<List<String>>(emptyList())
    val games: StateFlow<List<String>> = _games.asStateFlow()

    private val _apps = MutableStateFlow<List<AppEntry>>(emptyList())
    val apps: StateFlow<List<AppEntry>> = _apps.asStateFlow()

    private val _appsFailed = MutableStateFlow(false)
    val appsFailed: StateFlow<Boolean> = _appsFailed.asStateFlow()

    private val _appsLoading = MutableStateFlow(true)
    val appsLoading: StateFlow<Boolean> = _appsLoading.asStateFlow()

    private val _scenePkgs = MutableStateFlow<Map<String, String>>(emptyMap())
    val scenePkgs: StateFlow<Map<String, String>> = _scenePkgs.asStateFlow()

    private val labelCache = HashMap<String, String>()
    private var appsLoaded = false

    fun labelOf(pkg: String): String = labelCache[pkg] ?: pkg

    fun loadGames(force: Boolean = false) {
        viewModelScope.launch {
            val r = runCatching { Api.gamesList() }
            if (r.isFailure) {
                toast("读取游戏名单失败")
                return@launch
            }
            _games.value = r.getOrThrow()
            _listsLoaded = true
            ensureApps(force)
        }
    }

    @Volatile
    private var appsJob: Job? = null

    fun ensureApps(force: Boolean = false) {
        if (appsLoaded && !force) return
        if (appsJob?.isActive == true && !force) return
        appsJob = viewModelScope.launch {
            _appsLoading.value = true
            val r = runCatching { Api.appsAll(force) }
            if (r.isFailure) {
                _appsFailed.value = true
                toast("应用列表加载失败，可手动输入包名添加")
            } else {
                val list = r.getOrThrow()
                _apps.value = list
                for (e in list) labelCache[e.pkg] = e.label
                _appsFailed.value = false
                appsLoaded = true
            }
            _appsLoading.value = false
        }
    }

    fun loadScene() {
        viewModelScope.launch {
            // 首次失败多为启动时 root 通道拥挤：自动重试一次，避免一直“待判定”
            repeat(2) { attempt ->
                val r = runCatching { Api.scenePkgsGet() }
                if (r.isSuccess) {
                    _scenePkgs.value = r.getOrThrow()
                    _listsLoaded = true
                    ensureApps()
                    return@launch
                }
                if (attempt == 0) delay(1200)
            }
            ensureApps()
        }
    }

    /**
     * 加入游戏名单。
     *
     * 游戏与场景化日用统一判定：同一个包只能属于一处。
     * 命中游戏名单时模块直接进入游戏接管，场景封顶不再参与；
     * 若同时留在场景名单里，界面上会出现两处都"已添加"的错觉，
     * 因此这里先把它从所有场景名单里摘掉。
     */
    fun addGame(pkg: String) {
        viewModelScope.launch {
            val r = runCatching { Api.gamesAdd(pkg) }
            if (r.isFailure) {
                toast("添加失败：${r.exceptionOrNull()?.message ?: ""}")
                return@launch
            }
            val removed = removeFromAllScenes(pkg)
            toast(if (removed > 0) "已添加（已从场景名单移除）" else "已添加")
            _games.value = (_games.value + pkg).distinct().sorted()
        }
    }

    /** 把包从所有场景名单里移除；返回移除的场景数量。 */
    private suspend fun removeFromAllScenes(pkg: String): Int {
        val scenes = runCatching { Api.scenePkgsGet() }.getOrNull() ?: return 0
        var removed = 0
        for ((scene, raw) in scenes) {
            val list = raw.split(' ').map { it.trim() }.filter { it.isNotEmpty() }
            if (pkg !in list) continue
            runCatching { Api.scenePkgDel(scene, pkg) }.onSuccess { removed++ }
        }
        if (removed > 0) {
            runCatching { Api.scenePkgsGet() }.onSuccess { _scenePkgs.value = it }
        }
        return removed
    }

    fun delGame(pkg: String) {
        viewModelScope.launch {
            val r = runCatching { Api.gamesDel(pkg) }
            if (r.isFailure) {
                toast("移除失败：${r.exceptionOrNull()?.message ?: ""}")
                return@launch
            }
            toast("已移除")
            _games.value = _games.value.filterNot { it == pkg }
        }
    }

    fun addScenePkg(scene: String, pkg: String) {
        viewModelScope.launch {
            val r = runCatching { Api.scenePkgAdd(scene, pkg) }
            if (r.isFailure) {
                toast("添加失败：${r.exceptionOrNull()?.message ?: ""}")
                return@launch
            }
            // 与游戏名单互斥：进了场景就不再当游戏处理
            val wasGame = pkg in _games.value
            if (wasGame) {
                runCatching { Api.gamesDel(pkg) }
                _games.value = _games.value.filterNot { it == pkg }
            }
            toast(if (wasGame) "已添加（已从游戏名单移除），重启守护后生效" else "已添加，重启守护后生效")
            runCatching { Api.scenePkgsGet() }.onSuccess { _scenePkgs.value = it }
        }
    }

    fun delScenePkg(scene: String, pkg: String) {
        viewModelScope.launch {
            val r = runCatching { Api.scenePkgDel(scene, pkg) }
            if (r.isFailure) {
                toast("移除失败：${r.exceptionOrNull()?.message ?: ""}")
                return@launch
            }
            toast("已移除，重启守护后生效")
            runCatching { Api.scenePkgsGet() }.onSuccess { _scenePkgs.value = it }
        }
    }

    /** 场景名单（空格分隔字符串 → 列表）。 */
    fun sceneList(scene: String): List<String> =
        (_scenePkgs.value[scene] ?: "").split(' ').map { it.trim() }.filter { it.isNotEmpty() }.sorted()
}
