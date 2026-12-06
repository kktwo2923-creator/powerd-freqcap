package com.ktwo.freqcap.ui

import android.app.Application
import android.util.AtomicFile
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.ktwo.freqcap.data.Shell
import java.io.File
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

internal enum class SetupRoot { NotRequested, Requesting, Granted, Denied }

internal data class SetupState(
    val completed: Boolean,
    val root: SetupRoot = SetupRoot.NotRequested,
    val saving: Boolean = false,
    val error: String? = null,
)

class SetupViewModel(app: Application) : AndroidViewModel(app) {
    // Do not restore device-specific permissions from Android Backup on a different device.
    private val marker = AtomicFile(File(app.noBackupFilesDir, "initial-setup-v1"))
    private val _state = MutableStateFlow(SetupState(runCatching { marker.readFully().contentEquals(DONE) }.getOrDefault(false)))
    internal val state = _state.asStateFlow()

    internal fun requestRoot() {
        val current = _state.value
        if (current.completed || current.root == SetupRoot.Requesting || current.root == SetupRoot.Granted) return
        _state.value = current.copy(root = SetupRoot.Requesting, error = null)
        viewModelScope.launch {
            try {
                Shell.requestRootForSetup()
                _state.value = _state.value.copy(root = SetupRoot.Granted)
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                _state.value = _state.value.copy(root = SetupRoot.Denied,
                    error = "尚未取得 Root。请在 Root 管理器批准 FreqCap 后点重试。")
            }
        }
    }

    internal fun complete() {
        val current = _state.value
        if (current.completed || current.saving || current.root != SetupRoot.Granted) return
        _state.value = current.copy(saving = true, error = null)
        viewModelScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    val out = marker.startWrite()
                    try {
                        out.write(DONE)
                        marker.finishWrite(out)
                    } catch (e: Exception) {
                        marker.failWrite(out)
                        throw e
                    }
                    check(marker.readFully().contentEquals(DONE)) { "无法确认初始化标记" }
                }
                _state.value = _state.value.copy(completed = true, saving = false)
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                _state.value = _state.value.copy(saving = false, error = "无法保存初始化记录，请重试。")
            }
        }
    }

    private companion object {
        val DONE = "complete\n".toByteArray(Charsets.UTF_8)
    }
}
