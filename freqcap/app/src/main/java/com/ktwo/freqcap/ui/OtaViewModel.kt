package com.ktwo.freqcap.ui

import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.ktwo.freqcap.data.Ota
import com.ktwo.freqcap.data.OtaInstaller
import java.io.File
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

internal data class OtaViewState(
    val update: Ota.Update? = null,
    val file: File? = null,
    val busy: Boolean = false,
    val progress: Int? = null,
    val message: String = "",
    val error: Boolean = false,
)

class OtaViewModel(app: Application) : AndroidViewModel(app) {
    private val _states = MutableStateFlow<Map<Ota.Channel, OtaViewState>>(emptyMap())
    internal val states = _states.asStateFlow()

    private fun state(channel: Ota.Channel) = _states.value[channel] ?: OtaViewState()
    private fun change(channel: Ota.Channel, block: (OtaViewState) -> OtaViewState) =
        _states.update { it + (channel to block(it[channel] ?: OtaViewState())) }

    internal fun check(channel: Ota.Channel, localCode: Int) {
        if (localCode <= 0 || state(channel).busy) return
        change(channel) { OtaViewState(busy = true, message = "正在检查更新…") }
        viewModelScope.launch {
            try {
                val update = withContext(Dispatchers.IO) { Ota.check(channel, localCode) }
                change(channel) {
                    OtaViewState(update = update, message = if (update == null) "没有可用的更新" else "发现新版本 ${update.version}")
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                change(channel) { OtaViewState(message = "检查失败：${e.message ?: "无法连接更新服务"}", error = true) }
            }
        }
    }

    internal fun download(channel: Ota.Channel) {
        val current = state(channel)
        val update = current.update ?: return
        if (current.busy) return
        change(channel) { it.copy(file = null, busy = true, progress = 0, message = "正在下载…", error = false) }
        viewModelScope.launch {
            try {
                val app = getApplication<Application>()
                val dir = File(app.cacheDir, if (channel == Ota.Channel.App) "ota/apk" else "ota/module")
                val file = withContext(Dispatchers.IO) {
                    val scope = this
                    val candidate = Ota.download(update, dir, { scope.ensureActive() }) { pct ->
                        change(channel) { it.copy(progress = pct) }
                    }
                    try {
                        if (channel == Ota.Channel.App) OtaInstaller.verifyApk(app, candidate, update)
                        else Ota.checkModuleArchive(candidate, update)
                    } catch (e: Exception) {
                        candidate.delete()
                        throw e
                    }
                    candidate
                }
                change(channel) { it.copy(file = file, busy = false, progress = null, message = "下载并校验完成") }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                change(channel) { it.copy(busy = false, progress = null, message = "下载失败：${e.message ?: "请重试"}", error = true) }
            }
        }
    }

    internal fun exportModule(uri: Uri) {
        val channel = Ota.Channel.Module
        val current = state(channel)
        val file = current.file ?: return
        if (current.busy) return
        change(channel) { it.copy(busy = true, message = "正在保存模块…", error = false) }
        viewModelScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    file.inputStream().use { input ->
                        val out = getApplication<Application>().contentResolver.openOutputStream(uri, "w")
                            ?: error("无法写入所选位置")
                        out.use { input.copyTo(it) }
                    }
                }
                change(channel) { it.copy(busy = false, message = "模块 ZIP 已保存，可在 Root 管理器中安装") }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                change(channel) { it.copy(busy = false, message = "保存失败：${e.message ?: "请换一个保存位置"}", error = true) }
            }
        }
    }

    internal fun message(channel: Ota.Channel, text: String, error: Boolean = false) {
        change(channel) { it.copy(message = text, error = error) }
    }
}
