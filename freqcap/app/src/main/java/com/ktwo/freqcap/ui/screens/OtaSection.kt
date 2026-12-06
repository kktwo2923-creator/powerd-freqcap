package com.ktwo.freqcap.ui.screens

import android.content.Intent
import android.net.Uri
import android.provider.Settings
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel
import com.ktwo.freqcap.BuildConfig
import com.ktwo.freqcap.data.Ota
import com.ktwo.freqcap.data.OtaInstaller
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.HintText
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.KeyValueRow
import com.ktwo.freqcap.ui.PrimaryBtn
import com.ktwo.freqcap.ui.SecondaryBtn
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.OtaViewModel
import com.ktwo.freqcap.ui.OtaViewState
import com.ktwo.freqcap.util.Fmt

@Composable
internal fun OtaSection(moduleName: String, moduleCode: Int?, vm: OtaViewModel = viewModel()) {
    val states by vm.states.collectAsStateWithLifecycle()
    val context = LocalContext.current
    val apk = Ota.Channel.App
    val module = Ota.Channel.Module
    val appState = states[apk] ?: OtaViewState()
    val moduleState = states[module] ?: OtaViewState()
    val export = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        if (uri != null) vm.exportModule(uri)
    }

    UpdateCard("应用更新", BuildConfig.VERSION_NAME, BuildConfig.VERSION_CODE, appState,
        onCheck = { vm.check(apk, BuildConfig.VERSION_CODE) }, onDownload = { vm.download(apk) }, readyLabel = "安装更新") {
        val file = appState.file ?: return@UpdateCard
        if (!file.isFile) {
            vm.download(apk)
        } else {
            runCatching {
                if (!context.packageManager.canRequestPackageInstalls()) {
                    context.startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:${context.packageName}")))
                    vm.message(apk, "开启“允许来自此来源”后，返回再点安装。")
                } else {
                    context.startActivity(OtaInstaller.installIntent(context, file))
                    vm.message(apk, "请在 Android 安装器中确认更新。")
                }
            }.onFailure { vm.message(apk, "无法打开安装设置或安装器：${it.message ?: "请重试"}", error = true) }
        }
    }
    ColGap(12)
    val code = moduleCode?.takeIf { it > 0 }
    UpdateCard("模块更新", Fmt.versionText(moduleName), code, moduleState,
        onCheck = { if (code != null) vm.check(module, code) }, onDownload = { vm.download(module) }, readyLabel = "保存模块 ZIP") {
        val file = moduleState.file ?: return@UpdateCard
        if (!file.isFile) vm.download(module)
        else runCatching { export.launch("freqcap-module-${moduleState.update?.version ?: "update"}.zip") }
            .onFailure { vm.message(module, "无法打开文件保存界面，请重试。", error = true) }
    }
}

@Composable
private fun UpdateCard(
    title: String, localVersion: String, localCode: Int?, state: OtaViewState,
    onCheck: () -> Unit, onDownload: () -> Unit, readyLabel: String, onReady: () -> Unit,
) {
    SettingCard(title = title, icon = Icons.Info) {
        KeyValueRow("当前版本", localVersion)
        val detail = state.progress?.let { "正在下载 · $it%" } ?: state.message
        if (detail.isNotBlank()) {
            ColGap(8)
            if (state.error) HintText(detail) else CardDesc(detail)
        }
        if (localCode == null) {
            CardDesc("未读取到模块版本。安装配套模块、授权 Root 并返回后可检查更新。")
        } else {
            ColGap(10)
            if (state.update != null) {
                KeyValueRow("可用版本", state.update.version)
                if (state.update.changelog.isNotBlank()) CardDesc(state.update.changelog)
                ColGap(10)
                PrimaryBtn(if (state.file != null) readyLabel else "下载更新", Modifier.fillMaxWidth(), !state.busy) {
                    if (state.file != null) onReady() else onDownload()
                }
                ColGap(6)
                SecondaryBtn("重新检查", Modifier.fillMaxWidth(), !state.busy, onClick = onCheck)
            } else {
                PrimaryBtn(if (state.busy) "正在检查…" else "检查更新", Modifier.fillMaxWidth(), !state.busy, onClick = onCheck)
            }
        }
    }
}
