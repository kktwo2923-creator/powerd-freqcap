package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.Row
import androidx.compose.runtime.Composable
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.FooterText
import com.ktwo.freqcap.ui.GradientIconBox
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.KeyValueRow
import com.ktwo.freqcap.ui.MonoBox
import com.ktwo.freqcap.ui.ScreenColumn
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SmallButton
import com.ktwo.freqcap.ui.Tag
import com.ktwo.freqcap.util.Fmt
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.MiuixTheme

/** 关于内容（不含 ScreenColumn）：供设置页底部复用。 */
@Composable
fun AboutSection(vm: AppVm) {
    val prop by vm.prop.collectAsStateWithLifecycle()
    val changelog by vm.changelog.collectAsStateWithLifecycle()
    val title = prop.name.ifBlank { "自适配动态限频" }
    val author = prop.author.ifBlank { "—" }

        // ── Hero ────────────────────────────────────────────────────────
        SettingCard {
            Column(
                modifier = Modifier.fillMaxWidth().padding(vertical = 12.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                GradientIconBox(size = 72, radius = 22, icon = Icons.Bolt)
                ColGap(14)
                Text(
                    text = title,
                    fontSize = 22.sp,
                    fontWeight = FontWeight.Bold,
                    color = MiuixTheme.colorScheme.onSurfaceContainer,
                )
                ColGap(8)
                Tag(
                    text = Fmt.versionText(prop.version) + " · by " + author,
                    fg = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
                    bg = com.ktwo.freqcap.ui.AppSettings.accentForTheme().copy(alpha = 0.14f),
                )
            }
        }

        // ── 模块信息（固定顺序，值非空才显示）──────────────────────────
        SettingCard(title = "模块信息", icon = Icons.Info) {
            if (prop.name.isNotBlank()) KeyValueRow("名称", prop.name)
            if (prop.author.isNotBlank()) KeyValueRow("作者", prop.author)
            if (prop.description.isNotBlank()) KeyValueRow("简介", prop.description)
            if (prop.versionCode.isNotBlank()) KeyValueRow("版本代码", prop.versionCode)
            if (prop.name.isBlank() && prop.author.isBlank() &&
                prop.description.isBlank() && prop.versionCode.isBlank()
            ) {
                CardDesc("暂无")
            }
        }

        // ── 云更新：模块 / APP 两条线 ────────────────────────────────────
        val otaBusy by vm.otaBusy.collectAsStateWithLifecycle()
        val modOta by vm.modOta.collectAsStateWithLifecycle()
        val modMsg by vm.modOtaMsg.collectAsStateWithLifecycle()
        val busyAll by vm.otaBusy.collectAsStateWithLifecycle()
        SettingCard(title = "模块更新", icon = Icons.Info) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    CardDesc(modMsg.ifBlank { "当前模块 " + Fmt.versionText(prop.version) })
                }
                SmallButton(if (busyAll) "…" else "检查", enabled = !busyAll) { vm.checkModuleUpdate() }
            }
            if (modOta != null && modOta!!.hasUpdate) {
                ColGap(8)
                SmallButton("下载模块包 " + modOta!!.versionName) { vm.openModuleZip() }
                ColGap(6)
                CardDesc(modOta!!.changelog)
            }
        }

        // ── 云更新 ──────────────────────────────────────────────────────
        val ota by vm.otaInfo.collectAsStateWithLifecycle()
        val otaMsg by vm.otaMsg.collectAsStateWithLifecycle()
        var otaDialog by remember { mutableStateOf(false) }
        SettingCard(title = "检查更新", icon = Icons.Info) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    val cur = "当前版本 " + com.ktwo.freqcap.BuildConfig.VERSION_NAME
                    CardDesc(otaMsg.ifBlank { cur })
                }
                SmallButton(if (otaBusy) "…" else "检查", enabled = !otaBusy) {
                    vm.checkUpdate()
                }
            }
            if (ota != null && ota!!.hasUpdate) {
                ColGap(8)
                SmallButton(if (otaBusy) "处理中…" else "下载并安装 " + ota!!.versionName, enabled = !otaBusy) {
                    vm.downloadAndInstall()
                }
                ColGap(6)
                CardDesc(ota!!.changelog)
            }
        }

        // ── 更新日志 ────────────────────────────────────────────────────
        SettingCard(title = "更新日志", icon = Icons.Info) {
            if (changelog.isBlank()) CardDesc("暂无") else MonoBox(changelog, maxHeight = 420)
        }

        // ── 页脚 ────────────────────────────────────────────────────────
        FooterText("WebUI 需在 KernelSU / Magisk WebUI 环境中打开")
        FooterText("游戏图标取自应用本身 APK")
}

/** 独立关于页（保留：若以后想拆回独立 Tab 可直接用）。 */
@Composable
fun AboutScreen(vm: AppVm) {
    ScreenColumn(vm) {
        AboutSection(vm)
    }
}
