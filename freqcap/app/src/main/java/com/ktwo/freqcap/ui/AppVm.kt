package com.ktwo.freqcap.ui

import android.app.Application
import android.os.SystemClock
import android.util.LruCache
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.ktwo.freqcap.data.Api
import com.ktwo.freqcap.data.AppEntry
import com.ktwo.freqcap.data.Clusters
import com.ktwo.freqcap.data.AppPolicy
import com.ktwo.freqcap.data.GpuConfig
import com.ktwo.freqcap.data.EM_KEY
import com.ktwo.freqcap.data.PASSIVE_KEY
import com.ktwo.freqcap.data.EnergyMode
import com.ktwo.freqcap.data.EnergyOptions
import com.ktwo.freqcap.data.EnergyPlan
import com.ktwo.freqcap.data.energyWritePermitted
import com.ktwo.freqcap.data.LimitMode
import com.ktwo.freqcap.data.ModuleProp
import com.ktwo.freqcap.data.SceneCapConfig
import com.ktwo.freqcap.data.RuntimeSample
import com.ktwo.freqcap.data.SaverSetting
import com.ktwo.freqcap.data.SaverStatus
import com.ktwo.freqcap.data.Shell
import com.ktwo.freqcap.data.Status
import com.ktwo.freqcap.data.TelemetrySnapshot
import com.ktwo.freqcap.data.evaluateTelemetry
import com.ktwo.freqcap.data.policyFor
import com.ktwo.freqcap.util.Fmt
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.stateIn
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

enum class Phase { Loading, Ready, NoRoot, NoModule }

internal data class AppInventoryState(
    val apps: List<AppEntry> = emptyList(),
    val loading: Boolean = true,
    val error: String? = null,
    val loaded: Boolean = false,
)

internal data class AppPolicyFeedback(val pkg: String, val message: String, val confirmed: Boolean)

internal data class AppPoliciesState(
    val policies: Map<String, AppPolicy> = emptyMap(),
    val supportsBlacklist: Boolean = false,
    val loaded: Boolean = false,
    val loading: Boolean = false,
    val error: String? = null,
    val savingPkg: String? = null,
    val feedback: AppPolicyFeedback? = null,
) {
    val canEdit: Boolean get() = loaded && !loading && error == null && savingPkg == null
}

/** 全应用状态：外壳（状态轮询 / 版本 / Toast）+ 首页 + 配置页 + 应用页。 */
class AppVm(app: Application) : AndroidViewModel(app) {

    // ── 外壳 ─────────────────────────────────────────────────────────────
    private val _phase = MutableStateFlow(Phase.Loading)
    val phase: StateFlow<Phase> = _phase.asStateFlow()

    private val _diag = MutableStateFlow("")
    val diag: StateFlow<String> = _diag.asStateFlow()

    /** 顶栏和页内实时信息都订阅同一快照，不分别收集原始状态和新鲜度。 */
    private val _telemetry = MutableStateFlow(TelemetrySnapshot())
    val telemetry: StateFlow<TelemetrySnapshot> = _telemetry.asStateFlow()

    private fun updateTelemetry(status: Status? = _telemetry.value.status): TelemetrySnapshot {
        val saved = _orig.value
        return evaluateTelemetry(
            status = status,
            elapsedRealtimeMs = SystemClock.elapsedRealtime(),
            uptimeMs = SystemClock.uptimeMillis(),
            configuredIntervalSec = saved["INTERVAL"]?.trim()?.toIntOrNull(),
            configuredMode = LimitMode.fromWire(saved["LIMIT_MODE"]),
        ).also { _telemetry.value = it }
    }

    private val _prop = MutableStateFlow(ModuleProp())
    val prop: StateFlow<ModuleProp> = _prop.asStateFlow()

    private val _changelog = MutableStateFlow("")
    val changelog: StateFlow<String> = _changelog.asStateFlow()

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
    private var connectJob: Job? = null
    private val statusMutex = Mutex()

    /** 失败后仅在用户点击重试时清缓存重新探测。 */
    fun retry() {
        if (connectJob?.isActive == true) return
        Shell.reset()
        _phase.value = Phase.Loading
        _diag.value = ""
        start()
    }

    fun start() {
        if (_phase.value != Phase.Loading || connectJob?.isActive == true) return
        connectJob = viewModelScope.launch {
            try {
                Shell.moduleDir()
                _phase.value = Phase.Ready
            } catch (e: CancellationException) {
                throw e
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
            // 状态轮询由 Activity 的前台生命周期管理。
            // 缓存应用名称供首页显示；应用策略进入应用页时再读。
            viewModelScope.launch {
                delay(3000)
                ensureApps()
            }
            viewModelScope.launch {
                delay(1200)
                refreshHome(manual = false)
            }
        }
    }

    /** 前台每秒轮询；过期计时独立于慢速或阻塞的 shell 请求。 */
    fun startPolling() {
        if (pollJob?.isActive == true) return
        updateTelemetry() // 从后台返回时同步校验，避免首帧继续显示过期状态。
        pollJob = viewModelScope.launch {
            launch {
                while (true) {
                    delay(1000)
                    updateTelemetry()
                }
            }
            while (true) {
                if (_phase.value == Phase.Ready) refreshStatusOnce()
                delay(1000)
            }
        }
    }

    fun stopPolling() {
        pollJob?.cancel()
        pollJob = null
    }

    fun refreshStatus() {
        viewModelScope.launch { refreshStatusOnce() }
    }

    private suspend fun refreshStatusOnce(): TelemetrySnapshot? = statusMutex.withLock {
        try {
            updateTelemetry(Api.status())
        } catch (e: CancellationException) {
            throw e
        } catch (_: Exception) {
            updateTelemetry()
            null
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

    fun restartDaemon() {
        if (_busy.value || _modeTarget.value != null || configuredMode() == LimitMode.Off) return
        viewModelScope.launch {
            _busy.value = true
            try {
                val result = runCatching { Api.restart() }
                val telemetry = refreshStatusOnce()
                if (result.isSuccess && telemetry?.liveStatus != null) {
                    toast("守护已重启")
                    refreshHome(manual = false)
                } else if (result.isSuccess && telemetry?.runtimeSample == RuntimeSample.Waiting) {
                    toast("守护已启动，正在等待新样本")
                } else {
                    toast("未确认守护重启，请查看运行日志")
                }
            } finally {
                _busy.value = false
            }
        }
    }

    // ── 设置页：常态省电 ────────────────────────────────────────────────
    internal data class SaverUi(
        val status: SaverStatus? = null,
        val busy: Boolean = false,
        val error: String? = null,
    )

    private val _saver = MutableStateFlow(SaverUi())
    internal val saver = _saver.asStateFlow()

    /** 在主线程同步占用 busy，避免连点和迟到的读取覆盖写入回读。 */
    internal fun updateSaver(setting: SaverSetting? = null, on: Boolean = false) {
        val current = _saver.value
        if (current.busy || _phase.value != Phase.Ready) return
        if (setting != null && (current.status == null || setting.value(current.status) == on)) return
        _saver.value = current.copy(busy = true, error = null)
        viewModelScope.launch {
            var failed = false
            try {
                if (setting != null) {
                    try {
                        Api.setSaver(setting, on)
                    } catch (e: CancellationException) {
                        throw e
                    } catch (_: Exception) {
                        failed = true
                    }
                }
                // 即使写入异常也回读，不显示未经确认的本地期望值。
                val actual = Api.saverStatus()
                _saver.value = SaverUi(status = actual)
                if (setting != null) toast(when {
                    failed -> "写入未确认，已显示回读状态"
                    setting.value(actual) != on -> "回读不一致，已显示实际配置"
                    else -> "省电配置已保存并回读"
                })
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                val reason = when {
                    e is Shell.NoRootException || e.message?.contains("root", ignoreCase = true) == true ->
                        "请授予 Root 权限后重试"
                    e is Shell.NoModuleException -> "找不到配套模块，请检查安装"
                    e.message == "未知命令" -> "当前模块不支持常态省电，请升级配套模块"
                    e is IllegalArgumentException || e is org.json.JSONException ->
                        "省电接口返回异常，请检查配套模块版本"
                    else -> "省电服务不可用，请检查 Root 权限及配套模块版本"
                }
                _saver.value = SaverUi(error = reason)
                if (setting != null) toast("回读失败，未确认省电配置")
            }
        }
    }

    // ── 首页 ─────────────────────────────────────────────────────────────
    private val _logText = MutableStateFlow("")
    val logText: StateFlow<String> = _logText.asStateFlow()

    private val _logLines = MutableStateFlow(200)
    val logLines: StateFlow<Int> = _logLines.asStateFlow()

    private val _autoRefresh = MutableStateFlow(AppSettings.swAutoRefresh)
    val autoRefresh: StateFlow<Boolean> = _autoRefresh.asStateFlow()

    private val _lastRefresh = MutableStateFlow("")
    val lastRefresh: StateFlow<String> = _lastRefresh.asStateFlow()

    private val _homeLoading = MutableStateFlow(true)
    val homeLoading: StateFlow<Boolean> = _homeLoading.asStateFlow()

    private var homeJob: Job? = null
    private var homeRefreshJob: Job? = null
    private var logSelectionJob: Job? = null
    private var tickForLog = 0
    private val logMutex = Mutex()

    private suspend fun readLog(manual: Boolean) = logMutex.withLock {
        val lines = _logLines.value
        try {
            val log = Api.log(lines)
            if (lines == _logLines.value) {
                _logText.value = log
                _lastRefresh.value = Fmt.hhmm()
            }
        } catch (e: CancellationException) {
            throw e
        } catch (_: Exception) {
            if (manual) toast("日志读取失败，保留上次日志")
        }
    }

    fun refreshHome(manual: Boolean) {
        if (homeRefreshJob?.isActive == true) return
        homeRefreshJob = viewModelScope.launch {
            launch {
                val result = refreshStatusOnce()
                _homeLoading.value = false
                if (manual && result == null) toast("状态读取失败")
            }
            readLog(manual)
        }
    }

    fun setLogLines(n: Int) {
        _logLines.value = n
        logSelectionJob?.cancel()
        logSelectionJob = viewModelScope.launch { readLog(manual = false) }
    }

    fun setAutoRefresh(on: Boolean) {
        AppSettings.setSwitch(getApplication<Application>(), "auto_refresh", on)
        _autoRefresh.value = on
        if (on) startLogPolling() else stopLogPolling()
    }

    fun startLogPolling() {
        if (!_autoRefresh.value || homeJob?.isActive == true) return
        homeJob = viewModelScope.launch {
            while (true) {
                delay(5000)
                if (_phase.value != Phase.Ready) continue
                val every = if (_logLines.value >= 500) 2 else 1
                if (tickForLog++ % every != 0) continue
                readLog(manual = false)
            }
        }
    }

    fun stopLogPolling() {
        homeJob?.cancel()
        homeJob = null
    }

    // ── 配置页 ───────────────────────────────────────────────────────────
    private val _conf = MutableStateFlow<Map<String, String>>(emptyMap())
    val conf: StateFlow<Map<String, String>> = _conf.asStateFlow()

    private val _orig = MutableStateFlow<Map<String, String>>(emptyMap())
    val orig: StateFlow<Map<String, String>> = _orig.asStateFlow()

    private val _clusters = MutableStateFlow<Clusters?>(null)
    val clusters: StateFlow<Clusters?> = _clusters.asStateFlow()

    private val _energyPlan = MutableStateFlow<EnergyPlan?>(null)
    internal val energyPlan: StateFlow<EnergyPlan?> = _energyPlan.asStateFlow()
    private val _energyBusy = MutableStateFlow(false)
    val energyBusy: StateFlow<Boolean> = _energyBusy.asStateFlow()
    private val _energyError = MutableStateFlow<String?>(null)
    val energyError: StateFlow<String?> = _energyError.asStateFlow()

    private val _configLoading = MutableStateFlow(true)
    val configLoading: StateFlow<Boolean> = _configLoading.asStateFlow()

    private val _saving = MutableStateFlow(false)
    val saving: StateFlow<Boolean> = _saving.asStateFlow()

    private val _modeTarget = MutableStateFlow<LimitMode?>(null)
    val modeTarget = _modeTarget.asStateFlow()

    private val _waltBusy = MutableStateFlow(false)
    val waltBusy = _waltBusy.asStateFlow()

    private val configMutex = Mutex()

    private fun configuredMode() = LimitMode.fromWire(_orig.value["LIMIT_MODE"])

    private val _bakAvailable = MutableStateFlow(false)
    val bakAvailable: StateFlow<Boolean> = _bakAvailable.asStateFlow()

    private val _bakHint = MutableStateFlow("")
    val bakHint: StateFlow<String> = _bakHint.asStateFlow()

    private fun canEditGpuKey(key: String) =
        GpuConfig.defaultFor(key) == null || _clusters.value?.gpu?.supported == true

    private fun isDraftChange(key: String, value: String, base: Map<String, String>): Boolean =
        value.trim() != (base[key]?.trim() ?: GpuConfig.defaultFor(key).orEmpty())

    fun setConf(key: String, value: String) {
        if (SceneCapConfig.isKey(key)) {
            if (key !in _orig.value || _saving.value || SceneCapConfig.normalize(value) == null) return
        } else if (key !in numericRanges && key !in toggleKeys) return
        if (!canEditGpuKey(key) || (key in toggleKeys && value.trim() !in setOf("0", "1"))) return
        _conf.value = _conf.value.toMutableMap().apply { put(key, value) }
        bump()
    }

    /** 脏键集合（比较前 trim）；能力未确认的 GPU 编辑不会被提交。 */
    val dirtyKeys: Set<String>
        get() {
            tick.intValue
            val base = _orig.value
            return _conf.value.asSequence()
                .filter { (k, v) -> canEditGpuKey(k) && isDraftChange(k, v, base) }
                .mapTo(LinkedHashSet()) { it.key }
        }

    fun revertAll() {
        _conf.value = _orig.value
        bump()
    }

    private var configLoadingJob: Job? = null

    fun loadConfigPage() {
        if (configLoadingJob?.isActive == true) return
        configLoadingJob = viewModelScope.launch {
            _configLoading.value = true
            try {
                val result = runCatching { fetchConfigPage() }
                if (result.isFailure) {
                    delay(1200)
                    if (runCatching { fetchConfigPage() }.isFailure) toast("读取配置失败")
                }
            } finally {
                _configLoading.value = false
            }
            _bakAvailable.value = runCatching { Api.confBak() }.getOrDefault(false)
        }
    }

    private suspend fun fetchConfigPage() = configMutex.withLock {
        val (actual, cl) = Api.configPage()
        applyConfSnapshot(actual)
        _clusters.value = cl
    }

    fun readEnergy() {
        if (_energyBusy.value) return
        _energyBusy.value = true
        _energyError.value = null
        viewModelScope.launch {
            try {
                val code = Shell.moduleEndpoint().versionCode
                if (code < 1412) {
                    _energyPlan.value = null
                    _energyError.value = "需要 1412 或更新版本的模块"
                    return@launch
                }
                configMutex.withLock {
                    val (saved, topology) = Api.configPage()
                    applyConfSnapshot(saved)
                    _clusters.value = topology
                    check(EnergyOptions.read(code, saved).supported)
                    val plan = Api.energyPlan(code)
                    _energyPlan.value = plan
                    if (!plan.matches(topology)) _energyError.value = "未能核对 CPU 频率表，当前仅可预览。"
                }
            } catch (e: CancellationException) { throw e }
            catch (_: Exception) { _energyPlan.value = null; _energyError.value = "读取能量模型失败，请检查模块状态后重试" }
            finally { _energyBusy.value = false }
        }
    }

    fun setEnergy(key: String, value: String) {
        if (_energyBusy.value || _saving.value || _modeTarget.value != null || _waltBusy.value || _busy.value) {
            toast("正在读取或保存，请稍后重试")
            return
        }
        val expected = _orig.value[key]
        _energyBusy.value = true
        _saving.value = true
        _energyError.value = null
        viewModelScope.launch {
            try {
                val code = Shell.moduleEndpoint().versionCode
                configMutex.withLock {
                    val before = Api.confGet()
                    applyConfSnapshot(before)
                    if (before[key] != expected) {
                        _energyError.value = "配置已经变化，已同步最新值，请重新选择。"
                        return@withLock
                    }
                    val requiresPlan = (key == EM_KEY && value in setOf(EnergyMode.Apply.wire, EnergyMode.Compat.wire, EnergyMode.Auto.wire)) ||
                        (key == PASSIVE_KEY && value == "1")
                    if (requiresPlan) {
                        _energyPlan.value = null
                        _clusters.value = Api.clusters()
                        _energyPlan.value = Api.energyPlan(code)
                    }
                    if (!energyWritePermitted(code, before, key, value, _energyPlan.value, _clusters.value) ||
                        (requiresPlan && _energyPlan.value?.configured?.wire != before[EM_KEY])) {
                        _energyError.value = com.ktwo.freqcap.data.energyBlockReason(code, before, key, value, _energyPlan.value, _clusters.value)
                            ?: "配置或能量表已经变化，请刷新后重试。"
                        return@withLock
                    }
                    Api.setEnergy(code, key, value)
                    val actual = Api.confGet()
                    applyConfSnapshot(actual)
                    check(actual[key] == value)
                    toast("已保存并回读，运行状态以守护采样为准")
                }
                refreshStatusOnce()
            } catch (e: CancellationException) { throw e }
            catch (_: Exception) { _energyError.value = "未能确认写入，请刷新后核对。" }
            finally { _saving.value = false; _energyBusy.value = false }
        }
    }

    /** 回到前台时重新读取模块配置，保留 App 尚未保存的编辑。 */
    fun syncConfig() {
        if (_phase.value != Phase.Ready) return
        viewModelScope.launch {
            configMutex.withLock { runCatching { Api.confGet() }.onSuccess { applyConfSnapshot(it) } }
        }
    }

    /** mode_set 自己应用模式；不写旧开关、不手动重启，并单独等待运行状态确认。 */
    fun applyLimitMode(mode: LimitMode) {
        if (_modeTarget.value != null || _saving.value || _waltBusy.value || _busy.value || _orig.value.isEmpty()) return
        _modeTarget.value = mode
        viewModelScope.launch {
            try {
                val saved = configMutex.withLock {
                    runCatching {
                        Api.modeSet(mode)
                        val actual = Api.confGet()
                        applyConfSnapshot(actual)
                        check(configuredMode() == mode) { "配置未按预期保存" }
                    }
                }
                if (saved.isFailure) {
                    toast("未确认模式切换：${saved.exceptionOrNull()?.message ?: "请刷新配置"}")
                    return@launch
                }
                // The current daemon may sleep for up to 60 seconds between reads.
                repeat(65) {
                    val sample = refreshStatusOnce()
                    val applied = if (mode == LimitMode.Off) {
                        sample?.runtimeSample == RuntimeSample.Stopped && sample.configuredMode == LimitMode.Off
                    } else {
                        sample?.liveStatus?.limitMode == mode
                    }
                    if (applied) {
                        toast(if (mode == LimitMode.Off) "限频已关闭" else "限频模式已生效")
                        return@launch
                    }
                    delay(1000)
                }
                toast("模式配置已保存，尚未确认生效，请查看运行状态")
            } finally {
                _modeTarget.value = null
            }
        }
    }

    /** WALT 单项写入并回读，不调用 mode_set/restart。运行态由状态轮询更新。 */
    fun setWaltEnabled(on: Boolean) {
        if (_waltBusy.value || _modeTarget.value != null || _saving.value || _busy.value) return
        if (_telemetry.value.status?.canConfigureWalt != true || _orig.value["WALT_CAP_ENABLED"]?.trim() !in setOf("0", "1")) return
        _waltBusy.value = true
        viewModelScope.launch {
            try {
                val value = if (on) "1" else "0"
                val result = configMutex.withLock {
                    runCatching {
                        Api.confSet("WALT_CAP_ENABLED", value)
                        val actual = Api.confGet()
                        applyConfSnapshot(actual)
                        check(actual["WALT_CAP_ENABLED"]?.trim() == value) { "配置回读值不一致" }
                    }
                }
                if (result.isSuccess) {
                    toast("WALT 配置已保存，以当前运行状态为准")
                    refreshStatusOnce()
                } else {
                    toast("未确认 WALT 设置：${result.exceptionOrNull()?.message ?: "请刷新配置"}")
                }
            } finally {
                _waltBusy.value = false
            }
        }
    }

    private val toggleKeys = setOf("SCENE_ENABLED", GpuConfig.ENABLED_KEY, "SMART_LEARN")
    private val numericRanges = mapOf(
        "INTERVAL" to 1..60,
        GpuConfig.PCT_KEY to GpuConfig.PCT_RANGE,
        "CPU_PCT_BIG" to 1..100, "CPU_PCT_MID2" to 1..100,
        "CPU_PCT_MID" to 1..100, "CPU_PCT_LITTLE" to 1..100,
        "SCENE_STATIC_PCT" to 1..100,
        "SCENE_MEDIA_PCT" to 1..100, "SCENE_MUSIC_PCT" to 1..100,
        "SCENE_SOCIAL_PCT" to 1..100, "SCENE_READING_PCT" to 1..100,
        "SCENE_NAV_PCT" to 1..100, "SCENE_CAMERA_PCT" to 1..100,
    )

    fun saveConf() {
        if (_saving.value || _modeTarget.value != null || _waltBusy.value || _busy.value) return
        val submitted = LinkedHashMap<String, String>()
        for (k in dirtyKeys) {
            val raw = _conf.value.getValue(k).trim()
            val range = numericRanges[k]
            val value = when {
                SceneCapConfig.isKey(k) -> SceneCapConfig.normalize(raw)?.takeIf { k in _orig.value } ?: run {
                    toast("场景频点无效或配套模块不支持，请重新读取配置")
                    return
                }
                range == null -> raw
                else -> {
                    val n = raw.toIntOrNull() ?: run {
                        toast("请输入有效的数字")
                        return
                    }
                    n.coerceIn(range).toString()
                }
            }
            submitted[k] = value
        }
        if (submitted.isEmpty()) return
        _saving.value = true
        viewModelScope.launch {
            try {
                configMutex.withLock {
                    val acceptedDrafts = LinkedHashMap<String, String>()
                    var failure: String? = null
                    val order = submitted.keys.toMutableList()
                    if (GpuConfig.ENABLED_KEY in order && GpuConfig.PCT_KEY in order) {
                        order.remove(GpuConfig.ENABLED_KEY)
                        val offset = if (submitted[GpuConfig.ENABLED_KEY] == "1") 1 else 0
                        order.add(order.indexOf(GpuConfig.PCT_KEY) + offset, GpuConfig.ENABLED_KEY)
                    }
                    for (key in order) {
                        val value = submitted.getValue(key)
                        val draft = _conf.value[key].orEmpty()
                        val result = runCatching { Api.confSet(key, value) }
                        if (result.isFailure) {
                            failure = result.exceptionOrNull()?.message ?: "未知错误"
                            break
                        }
                        acceptedDrafts[key] = draft
                    }
                    val readback = runCatching { Api.confGet() }.getOrNull()
                    val confirmed = if (readback == null) emptyMap() else acceptedDrafts.filterKeys {
                        readback[it]?.trim() == submitted[it]
                    }
                    if (readback != null) applyConfSnapshot(readback, confirmed)
                    when {
                        failure != null -> toast("已确认保存 ${confirmed.size} 项，其余未确认：$failure")
                        readback == null -> toast("写入已发送，但回读失败，请刷新确认")
                        confirmed.size != submitted.size -> toast("已确认保存 ${confirmed.size} 项，其余回读不一致")
                        else -> toast("已保存 ${confirmed.size} 项，守护运行时自动读取")
                    }
                }
            } finally {
                _saving.value = false
            }
        }
    }

    private fun applyConfSnapshot(actual: Map<String, String>, committedDrafts: Map<String, String> = emptyMap()) {
        val cur = _conf.value
        val base = _orig.value
        val remaining = cur.filter { (k, v) -> v.trim() != base[k].orEmpty().trim() && committedDrafts[k] != v }
        _conf.value = actual + remaining
        _orig.value = actual
        updateTelemetry()
        bump()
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
    private val _appInventory = MutableStateFlow(AppInventoryState())
    internal val appInventory: StateFlow<AppInventoryState> = _appInventory.asStateFlow()
    val apps: StateFlow<List<AppEntry>> = appInventory.map { it.apps }
        .stateIn(viewModelScope, SharingStarted.Eagerly, emptyList())

    private val labelCache = LruCache<String, String>(2048)
    private var appsJob: Job? = null
    private var appLabelsJob: Job? = null

    internal fun labelOf(pkg: String): String = labelCache.get(pkg) ?: pkg

    private val _appPolicies = MutableStateFlow(AppPoliciesState())
    internal val appPolicies: StateFlow<AppPoliciesState> = _appPolicies.asStateFlow()

    /** UI calls on Main. Serialize reads and writes so a late refresh cannot overwrite a confirmed save. */
    internal fun loadAppPolicies(force: Boolean = false) {
        ensureApps(force = force || _appInventory.value.error != null)
        val current = _appPolicies.value
        if (current.loading || current.savingPkg != null) return
        _appPolicies.value = current.copy(loading = true, error = null, feedback = null)
        viewModelScope.launch {
            _appPolicies.value = try {
                val snapshot = Api.appPoliciesGet()
                AppPoliciesState(policies = snapshot.policies, supportsBlacklist = snapshot.supportsBlacklist, loaded = true)
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                current.copy(loading = false, error = e.appPolicyError(), feedback = null)
            }
        }
    }

    internal fun setAppPolicy(pkg: String, policy: AppPolicy) {
        val current = _appPolicies.value
        if (!current.canEdit || current.policies.policyFor(pkg) == policy) return
        if (policy == AppPolicy.Blacklist && !current.supportsBlacklist) {
            toast("请先升级配套模块以使用黑名单")
            return
        }
        _appPolicies.value = current.copy(savingPkg = pkg, feedback = null)
        viewModelScope.launch {
            var written = false
            try {
                Api.appPolicySet(pkg, policy)
                written = true
                val actual = Api.appPoliciesGet()
                check(actual.policies.policyFor(pkg) == policy && (policy != AppPolicy.Blacklist || actual.supportsBlacklist)) {
                    "回读的策略与所选策略不一致"
                }
                _appPolicies.value = AppPoliciesState(
                    policies = actual.policies,
                    supportsBlacklist = actual.supportsBlacklist,
                    loaded = true,
                    feedback = AppPolicyFeedback(pkg, "已保存：${policy.label}", confirmed = true),
                )
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                val title = if (written) "保存未确认" else "保存失败"
                _appPolicies.value = current.copy(
                    error = if (written) e.appPolicyError() else null,
                    feedback = AppPolicyFeedback(
                        pkg, "$title：${e.appPolicyError()}。仍显示上次确认的策略，请刷新后重试。",
                        confirmed = false,
                    ),
                )
            }
        }
    }

    private fun Exception.appPolicyError(): String = message?.takeIf { it.isNotBlank() } ?: "未知错误"

    /** Called on Main. Both commands query live inventory; every caller can share an active read. */
    fun ensureApps(force: Boolean = false) {
        if (appsJob?.isActive == true || (!force && _appInventory.value.loaded)) return
        appsJob = viewModelScope.launch {
            _appInventory.value = _appInventory.value.copy(loading = true, error = null)
            val apps = try {
                Api.appsAll(force).map { app ->
                    if (app.label != app.pkg) {
                        labelCache.put(app.pkg, app.label)
                        app
                    } else app.copy(label = labelOf(app.pkg))
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                _appInventory.value = _appInventory.value.copy(
                    loading = false,
                    error = com.ktwo.freqcap.data.inventoryReadHint(
                        rootUnavailable = e is Shell.NoRootException,
                        detail = e.message,
                    ),
                )
                return@launch
            }
            _appInventory.value = AppInventoryState(apps = apps, loading = false, loaded = true)
            fillAppLabels(apps)
        }
    }

    /** PackageManager is best effort (e.g. work profile packages may not be visible here). */
    @Suppress("DEPRECATION")
    private fun fillAppLabels(apps: List<AppEntry>) {
        appLabelsJob?.cancel()
        val unresolved = apps.filter { it.label == it.pkg }
        if (unresolved.isEmpty()) return
        appLabelsJob = viewModelScope.launch {
            val labels = withContext(Dispatchers.IO) {
                val pm = getApplication<Application>().packageManager
                buildMap {
                    for (app in unresolved) {
                        ensureActive()
                        val label = try {
                            pm.getApplicationInfo(app.pkg, 0).loadLabel(pm).toString().trim()
                        } catch (e: CancellationException) {
                            throw e
                        } catch (_: Exception) {
                            continue
                        }
                        if (label.isNotBlank() && label != app.pkg) put(app.pkg, label)
                    }
                }
            }
            val current = _appInventory.value
            if (labels.isEmpty() || current.apps !== apps) return@launch
            labels.forEach { (pkg, label) -> labelCache.put(pkg, label) }
            _appInventory.value = current.copy(apps = apps.map { app ->
                labels[app.pkg]?.let { app.copy(label = it) } ?: app
            })
        }
    }

}
