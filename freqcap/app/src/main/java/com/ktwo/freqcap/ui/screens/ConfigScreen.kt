package com.ktwo.freqcap.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.ktwo.freqcap.data.Clusters
import com.ktwo.freqcap.data.CpuCluster
import com.ktwo.freqcap.data.GovList
import com.ktwo.freqcap.data.GovParam
import com.ktwo.freqcap.data.GovTunables
import com.ktwo.freqcap.ui.AppVm
import com.ktwo.freqcap.ui.CardDesc
import com.ktwo.freqcap.ui.ChoiceDialog
import com.ktwo.freqcap.ui.ColGap
import com.ktwo.freqcap.ui.CollapsibleHeader
import com.ktwo.freqcap.ui.ConfirmDialog
import com.ktwo.freqcap.ui.DirtyChip
import com.ktwo.freqcap.ui.HintText
import com.ktwo.freqcap.ui.Icons
import com.ktwo.freqcap.ui.InputField
import com.ktwo.freqcap.ui.MonoBox
import com.ktwo.freqcap.ui.NumberField
import com.ktwo.freqcap.ui.PctSliderField
import com.ktwo.freqcap.ui.PrimaryBtn
import com.ktwo.freqcap.ui.RowGap
import com.ktwo.freqcap.ui.ScreenColumn
import com.ktwo.freqcap.ui.SecondaryBtn
import com.ktwo.freqcap.ui.SectionTitle
import com.ktwo.freqcap.ui.SegRow
import com.ktwo.freqcap.ui.SelectField
import com.ktwo.freqcap.ui.SettingCard
import com.ktwo.freqcap.ui.SmallButton
import com.ktwo.freqcap.ui.SwitchField
import com.ktwo.freqcap.ui.WeightedRow
import com.ktwo.freqcap.util.Fmt
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.Slider
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.MiuixTheme
import kotlin.math.roundToInt

// ─────────────────────────────────────────────────────────────────────────────
// 配置页：骨架 + 全局配置 + 日用配置（CPU / GPU / 调速器）+ 操作卡 + 配置备份卡
// 文案与 WebUI 规格书 §3.1/§3.2/§3.3/§3.5/§3.6/§8.2/§8.4 逐字一致。
// ─────────────────────────────────────────────────────────────────────────────

/** 页面入口。子页：0 全局配置 / 1 日用配置 / 2 深度睡眠 / 3 游戏配置。 */
@Composable
fun ConfigScreen(vm: AppVm) {
    var subTab by remember { mutableIntStateOf(0) }
    val loading by vm.configLoading.collectAsStateWithLifecycle()

    ScreenColumn(vm) {
        SegRow(
            options = listOf("全局配置", "日用配置", "深度睡眠", "游戏配置"),
            selected = subTab,
        ) { subTab = it }
        ColGap(14)

        if (loading) {
            Box(
                modifier = Modifier.fillMaxWidth().padding(vertical = 28.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = "加载配置中…",
                    fontSize = 14.sp,
                    color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                )
            }
            // 加载中不渲染卡片：避免出现「加载提示 + 空卡片」的错位空白
        } else {
            when (subTab) {
                0 -> GlobalSection(vm)
                1 -> DailySection(vm)
                2 -> DeepSleepSection(vm)
                else -> GameSection(vm)
            }
            // 「操作」与「配置备份」在三个子页里都显示，顺序：子页内容 → 操作 → 配置备份
            OpsCard(vm)
            BackupCard(vm)
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 全局配置（§3.2）
// ─────────────────────────────────────────────────────────────────────────────

@Composable
private fun GlobalSection(vm: AppVm) {
    // 在函数体里读取配置快照（订阅重组），数值经 vm.confEdit 读取
    val conf by vm.conf.collectAsStateWithLifecycle()
    val interval = remember(conf) { vm.confEdit("INTERVAL", "3") }
    val grace = remember(conf) { vm.confEdit("GAME_EXIT_GRACE_SEC", "10") }
    val logFile = remember(conf) { vm.confEdit("LOG_FILE", "") }

    SectionTitle("基础")
    SettingCard {
        NumberField(
            label = "界面刷新间隔",
            value = interval,
            unit = "秒",
            summary = "仅影响 APP/WebUI 轮询；引擎采样由 AUX_SAMPLE_MS 决定",
            onValueChange = { vm.setConf("INTERVAL", it) },
        )
        NumberField(
            label = "游戏退出宽限",
            value = grace,
            unit = "秒",
            summary = "前台丢失后保持游戏态的时长",
            onValueChange = { vm.setConf("GAME_EXIT_GRACE_SEC", it) },
        )
    }

    SectionTitle("日志")
    SettingCard {
        InputField(
            label = "日志路径",
            value = logFile,
            summary = "必须位于模块目录内",
            onValueChange = { vm.setConf("LOG_FILE", it) },
        )
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 日用配置（§3.3）
// ─────────────────────────────────────────────────────────────────────────────

/** CPU 封顶滑杆的渲染参数（数值已在函数体里读出，作为捕获值传给卡片内容）。 */
private data class CpuRow(
    val confKey: String,
    val label: String,
    val pct: Int,
    val freqTag: String?,
    val hint: String?,
)

/** GPU 封顶滑杆的渲染参数。 */
private data class GpuRow(val pct: Int, val freqTag: String, val hint: String)

private val FIXED_CLUSTER_KEYS = listOf("big", "mid2", "mid", "little")

/** 出厂默认百分比：大核 44 / 次大核 50 / 中核 48 / 小核 60。 */
private fun defaultPct(key: String): Int = when (key) {
    "big" -> 44
    "mid2" -> 50
    "mid" -> 48
    "little" -> 60
    else -> 50
}

/** 同 key 合并（多个 policy 同档位合成一条，取最高频者做频率标签）。cl == null 时返回 null。 */
private fun mergeClusters(cl: Clusters?): List<CpuCluster>? {
    if (cl == null) return null
    val merged = LinkedHashMap<String, CpuCluster>()
    for (c in cl.cpu) {
        val prev = merged[c.key]
        if (prev == null || c.maxKhz > prev.maxKhz) merged[c.key] = c
    }
    return merged.values.toList()
}

/** 「常态调速器」提示行（§3.3.3）。 */
private fun govHintText(gl: GovList?): String {
    val cur = gl?.current ?: ""
    return "选项按本机 scaling_available_governors 探测" + if (cur.isNotEmpty()) "，系统当前为 $cur" else ""
}

@Composable
private fun DailySection(vm: AppVm) {
    val conf by vm.conf.collectAsStateWithLifecycle()
    val clusters by vm.clusters.collectAsStateWithLifecycle()
    val govList by vm.govList.collectAsStateWithLifecycle()
    val tun by vm.govTunables.collectAsStateWithLifecycle()

    // —— CPU 封顶：按本机识别到的簇，同 key 合并 ——
    val merged = remember(clusters, conf) { mergeClusters(clusters) }
    val cpuRows: List<CpuRow> = if (merged == null) {
        FIXED_CLUSTER_KEYS.map { k ->
            CpuRow(
                confKey = Fmt.clusterConfKey(k),
                label = Fmt.clusterLabel(k),
                pct = vm.confInt(Fmt.clusterConfKey(k), defaultPct(k)),
                freqTag = null,
                hint = null,
            )
        }
    } else {
        merged.map { c ->
            val ck = Fmt.clusterConfKey(c.key)
            val pct = vm.confInt(ck, defaultPct(c.key))
            CpuRow(
                confKey = ck,
                label = Fmt.clusterLabel(c.key),
                pct = pct,
                freqTag = Fmt.freqTextKhz(Fmt.snap(c.freqs, c.maxKhz * pct / 100)),
                hint = "簇最高 " + Fmt.freqTextKhz(c.maxKhz),
            )
        }
    }

    SectionTitle("CPU 频率上限")
    SettingCard {
        Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Icon(
                imageVector = Icons.Chip,
                contentDescription = null,
                tint = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
                modifier = Modifier.size(14.dp),
            )
            CardDesc(" 按本机实际识别到的 CPU 簇显示")
        }
        ColGap(12)
        for (r in cpuRows) {
            PctSliderField(
                label = r.label,
                value = r.pct,
                range = 1..100,
                freqTag = r.freqTag,
                hint = r.hint,
                onValueChange = { vm.setConf(r.confKey, it.toString()) },
            )
        }
    }

    // —— GPU 封顶（仅当识别到 GPU 时显示） ——
    val gpu = clusters?.gpu
    val gpuRow: GpuRow? = if (gpu == null) {
        null
    } else {
        val pct = vm.confInt("GPU_PCT", 38)
        GpuRow(
            pct = pct,
            freqTag = Fmt.freqTextHz(Fmt.snap(gpu.freqsHz, gpu.maxHz * pct / 100)),
            hint = Fmt.gpuHint(gpu),
        )
    }
    val boostChecked = vm.confOf("GPU_BOOST_CONTROL", "1") != "0"
    if (gpuRow != null) {
        val gr = gpuRow
        SectionTitle("GPU 频率上限")
        SettingCard {
            PctSliderField(
                label = "GPU 封顶",
                value = gr.pct,
                range = 1..100,
                freqTag = gr.freqTag,
                hint = gr.hint,
                onValueChange = { vm.setConf("GPU_PCT", it.toString()) },
            )
            SwitchField(
                label = "控制 GPU Boost",
                checked = boostChecked,
                summary = "允许模块把 GPU Boost 下限压到最低档",
                onCheckedChange = { vm.setConf("GPU_BOOST_CONTROL", if (it) "1" else "0") },
            )
        }
    }

    // —— 调速器（§3.3.3） ——
    val curGov = vm.confOf("CPU_GOVERNOR")
    val govOpts = remember(curGov, govList) { buildGovOptions(curGov, govList) }
    val govSel = govOpts.indexOfFirst { it.value == curGov }.let { if (it < 0) 0 else it }
    val govHint = govHintText(govList)

    SectionTitle("调速器")
    SettingCard {
        var govDialog by remember { mutableStateOf(false) }
        SelectField(text = govOpts[govSel].label) { govDialog = true }
        ColGap(8)
        HintText(govHint)
        ColGap(10)
        CardDesc("选定值仅在守护启动时应用一次；辅助调速器不会切换调速器。")
        // 内核参数总开关：默认关闭；关闭时连折叠区一起不显示
        val govTuneOn = vm.confOf("GOV_TUNE_ENABLED") == "1"
        ColGap(4)
        SwitchField(
            label = "启用内核参数调整",
            checked = govTuneOn,
            summary = "默认关闭；开启后按下方各项写入调速器节点，退出时自动恢复",
        ) { vm.setConf("GOV_TUNE_ENABLED", if (it) "1" else "0") }
        // 委托属性不能直接智能转换：先落到普通局部变量
        val tunNow = tun
        if (govTuneOn && tunNow != null && tunNow.present && tunNow.groups.isNotEmpty()) {
            ColGap(12)
            GovTunablesSection(vm, tunNow)
        }
        ChoiceDialog(
            show = govDialog,
            title = "常态调速器",
            options = govOpts.map { it.label },
            selected = govSel,
            onPick = { i ->
                val v = govOpts.getOrNull(i)?.value ?: ""
                vm.setConf("CPU_GOVERNOR", v)
                vm.reloadGovTunables(v)
            },
            onDismiss = { govDialog = false },
        )
    }

    // —— 辅助调速器 + 场景化配置（进阶限频才显示；基础限频不包含这两项） ——
    if (vm.advancedMode()) {
        AuxSceneSection(vm)
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 深度睡眠（配置 Tab 第三个子页；独立守护，只做 Doze 收口）
// ─────────────────────────────────────────────────────────────────────────────

@Composable
private fun DeepSleepSection(vm: AppVm) {
    val info by vm.dsInfo.collectAsStateWithLifecycle()
    val apps by vm.apps.collectAsStateWithLifecycle()
    var picker by remember { mutableStateOf("") }   // "" 关闭；white/push 打开选择器
    var query by remember { mutableStateOf("") }

    if (picker.isNotEmpty()) {
        AppPickerDialog(
            title = if (picker == "push") "添加推送白名单" else "添加永久豁免",
            apps = apps,
            added = (if (picker == "push") info?.push else info?.white)?.map { it.pkg }?.toSet() ?: emptySet(),
            query = query,
            onQuery = { query = it },
            onPick = { pkg -> vm.dsAdd(picker, pkg) },
            onDismiss = { picker = ""; query = "" },
        )
        vm.ensureApps()
    }

    SectionTitle("深度睡眠")
    SettingCard {
        SwitchField(
            label = "熄屏进入 Doze",
            checked = info?.enable == true,
            summary = "熄屏且未充电满 60 秒把系统压进深度空闲，亮屏或插电立即撤销",
        ) { vm.setDsEnabled(it) }
        ColGap(6)
        val st = when {
            info == null -> "读取中…"
            info?.enable != true -> "当前已关闭"
            info?.state == "dozing" -> "当前：深睡中"
            else -> "当前：守候中（等熄屏 60 秒）"
        }
        CardDesc(st)
    }

    ColGap(16)
    DsListCard(
        title = "永久豁免",
        desc = "完全不受 Doze 限制（等同系统「无限制」）。下面是按 SOC 名单给本机已安装应用写入的条目，可逐条删除。",
        key = "white",
        items = info?.white ?: emptyList(),
        onAdd = { picker = "white" },
        onDel = { vm.dsDel("white", it) },
    )

    ColGap(16)
    DsListCard(
        title = "推送白名单",
        desc = "熄屏后仍要收消息的包，深睡期间临时加进 Doze 白名单，退出时自动撤销。",
        key = "push",
        items = info?.push ?: emptyList(),
        onAdd = { picker = "push" },
        onDel = { vm.dsDel("push", it) },
    )

    ColGap(10)
    CardDesc("深度睡眠不冻结任何进程，也不改 CPU 频率与调速器；收口失败会自动重试并写日志。")
}

@Composable
private fun DsListCard(
    title: String,
    desc: String,
    key: String,
    items: List<com.ktwo.freqcap.data.DsEntry>,
    onAdd: () -> Unit,
    onDel: (String) -> Unit,
) {
    SectionTitle(title)
    SettingCard {
        CardDesc(desc)
        ColGap(8)
        if (items.isEmpty()) {
            HintText("（空）")
        } else {
            for (e in items) {
                Row(
                    modifier = Modifier.fillMaxWidth().padding(vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Column(Modifier.weight(1f)) {
                        Text(e.label, fontSize = 14.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        if (e.label != e.pkg) {
                            Text(
                                e.pkg,
                                fontSize = 11.sp,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                                color = top.yukonga.miuix.kmp.theme.MiuixTheme.colorScheme.onSurfaceContainerVariant,
                            )
                        }
                    }
                    Spacer(Modifier.size(8.dp))
                    SmallButton("删除") { onDel(e.pkg) }
                }
            }
        }
        ColGap(10)
        SmallButton("添加应用") { onAdd() }
    }
}

/** 从本机已安装应用里挑（带中文名、已添加状态、搜索） */
@Composable
private fun AppPickerDialog(
    title: String,
    apps: List<com.ktwo.freqcap.data.AppEntry>,
    added: Set<String>,
    query: String,
    onQuery: (String) -> Unit,
    onPick: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    androidx.compose.ui.window.Dialog(onDismissRequest = onDismiss) {
        Column(
            Modifier
                .fillMaxWidth()
                .clip(androidx.compose.foundation.shape.RoundedCornerShape(20.dp))
                .background(top.yukonga.miuix.kmp.theme.MiuixTheme.colorScheme.surfaceContainer)
                .padding(16.dp),
        ) {
                Text(title, fontSize = 16.sp, fontWeight = FontWeight.SemiBold)
                Spacer(Modifier.height(10.dp))
                com.ktwo.freqcap.ui.InputField(
                    label = "搜索",
                    value = query,
                    onValueChange = onQuery,
                )
                val kw = query.trim()
                val list = apps.filter {
                    kw.isEmpty() || it.label.contains(kw, true) || it.pkg.contains(kw, true)
                }.sortedBy { it.label }.take(120)
                Column(
                    Modifier.heightIn(max = 360.dp).verticalScroll(rememberScrollState()),
                ) {
                    if (list.isEmpty()) {
                        HintText("没有匹配的应用")
                    } else {
                        for (a in list) {
                            val has = added.contains(a.pkg)
                            Row(
                                modifier = Modifier.fillMaxWidth().padding(vertical = 7.dp),
                                verticalAlignment = Alignment.CenterVertically,
                            ) {
                                Column(Modifier.weight(1f)) {
                                    Text(a.label, fontSize = 14.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                    if (a.label != a.pkg) {
                                        Text(
                                            a.pkg,
                                            fontSize = 11.sp,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                            color = top.yukonga.miuix.kmp.theme.MiuixTheme.colorScheme.onSurfaceContainerVariant,
                                        )
                                    }
                                }
                                Spacer(Modifier.size(8.dp))
                                if (has) {
                                    Text("已添加", fontSize = 12.sp)
                                } else {
                                    SmallButton("添加") { onPick(a.pkg) }
                                }
                            }
                        }
                    }
                }
                Spacer(Modifier.height(10.dp))
                SmallButton("关闭") { onDismiss() }
        }
    }
}

private data class GovOpt(val value: String, val label: String)

/** 选项：`不干预（跟随系统）` + governors（当前排首位）+ 配置值不在列表时插到最前（§3.3.3）。 */
private fun buildGovOptions(current: String, gl: GovList?): List<GovOpt> {
    val out = ArrayList<GovOpt>()
    out.add(GovOpt("", "不干预（跟随系统）"))
    val govs = gl?.governors ?: emptyList()
    val ordered = ArrayList<String>()
    if (current.isNotEmpty() && govs.none { it == current }) ordered.add(current)
    ordered.addAll(govs)
    for (g in ordered) {
        val label = if (gl != null && g == gl.current) "$g（系统当前）" else g
        out.add(GovOpt(g, label))
    }
    return out
}

// ─────────────────────────────────────────────────────────────────────────────
// 调速器内核参数折叠区（§3.3.3）
// ─────────────────────────────────────────────────────────────────────────────

@Composable
private fun GovTunablesSection(vm: AppVm, tun: GovTunables) {
    val edits by vm.govEdits.collectAsStateWithLifecycle()
    var expanded by remember { mutableStateOf(false) }
    var helpOpen by remember { mutableStateOf(false) }

    val dirty = remember(edits, tun) { vm.govDirtyCount }
    val total = tun.groups.sumOf { it.params.size }
    val help = remember(tun) { buildHelpText(tun) }

    CollapsibleHeader(
        title = "调速器内核参数",
        expanded = expanded,
        onToggle = { expanded = !expanded },
        extra = {
            Text(
                text = "$total 项",
                fontSize = 12.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainerHigh,
            )
            if (dirty > 0) {
                RowGap(8)
                DirtyChip(dirty)
            }
            RowGap(8)
            SmallButton("说明") {
                helpOpen = !helpOpen
                expanded = true
            }
        },
    )

    if (!expanded) return

    ColGap(10)
    if (helpOpen) {
        HintText("各参数含义（调速器不同，实际可调项以本机为准）")
        ColGap(6)
        MonoBox(help)
        ColGap(12)
    }

    for (g in tun.groups) {
        Text(
            text = "POLICY " + g.policy.replace("policy", "") + " · CPU " + g.cpus.replace(",", "/"),
            fontSize = 12.sp,
            fontWeight = FontWeight.SemiBold,
            color = MiuixTheme.colorScheme.onSurfaceContainerHigh,
        )
        ColGap(6)
        for (pair in g.params.chunked(2)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(14.dp),
                verticalAlignment = Alignment.Top,
            ) {
                GovCell(vm, g.policy, pair[0], Modifier.weight(1f))
                if (pair.size > 1) {
                    GovCell(vm, g.policy, pair[1], Modifier.weight(1f))
                } else {
                    Spacer(Modifier.weight(1f))
                }
            }
            ColGap(2)
        }
        ColGap(10)
    }

    WeightedRow {
        SecondaryBtn(
            text = "放弃",
            modifier = Modifier.weight(1f),
            enabled = dirty > 0,
        ) { vm.discardGovEdits() }
        PrimaryBtn(
            text = if (dirty > 0) "保存 ($dirty)" else "保存",
            modifier = Modifier.weight(1f),
            enabled = dirty > 0,
        ) { vm.saveGovEdits() }
    }
}

/** 单个内核参数：中文名 + 脏值圆点 + 数值 + 紧凑滑杆。 */
@Composable
private fun GovCell(vm: AppVm, policy: String, p: GovParam, modifier: Modifier) {
    val edits by vm.govEdits.collectAsStateWithLifecycle()
    val key = policy + "/" + p.name
    val edited = edits[key]
    val orig = p.value.trim().toLongOrNull() ?: 0L
    val cur = vm.govValueOf(policy, p.name, orig)
    val dirty = edited != null && edited.toString() != p.value.trim()

    val lo = p.min
    val hi = if (p.max > p.min) p.max else p.min + 1
    val steps = ((hi - lo) / p.step - 1).coerceAtLeast(0L).toInt()

    Column(modifier = modifier) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                text = p.label,
                fontSize = 11.sp,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                modifier = Modifier.weight(1f),
            )
            if (dirty) {
                RowGap(4)
                Box(
                    Modifier
                        .size(4.dp)
                        .clip(CircleShape)
                        .background(com.ktwo.freqcap.ui.AppSettings.accentForTheme())
                )
            }
            RowGap(6)
            Text(
                text = Fmt.govValue(cur, p.unit),
                fontSize = 11.sp,
                color = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
            )
        }
        Slider(
            value = cur.coerceIn(lo, hi).toFloat(),
            onValueChange = { vm.setGovParam(policy, p.name, it.roundToInt().toLong()) },
            valueRange = lo.toFloat()..hi.toFloat(),
            steps = steps,
            height = 26.dp,
            modifier = Modifier.fillMaxWidth(),
        )
    }
}

/** 帮助面板正文：按参数名去重列出「中文标签 英文名 描述」。 */
private fun buildHelpText(tun: GovTunables): String {
    val seen = LinkedHashSet<String>()
    val lines = ArrayList<String>()
    for (g in tun.groups) {
        for (p in g.params) {
            if (seen.add(p.name)) lines.add(p.label + "  " + p.name + "  " + p.desc)
        }
    }
    return lines.joinToString("\n")
}

// ─────────────────────────────────────────────────────────────────────────────
// 操作卡（§3.5，三个子页共用）
// ─────────────────────────────────────────────────────────────────────────────

@Composable
private fun OpsCard(vm: AppVm) {
    val conf by vm.conf.collectAsStateWithLifecycle()
    val orig by vm.orig.collectAsStateWithLifecycle()
    val saving by vm.saving.collectAsStateWithLifecycle()
    val busy by vm.busy.collectAsStateWithLifecycle()
    val dirty = remember(conf, orig) { vm.dirtyKeys.size }

    SettingCard(title = "操作", trailing = { DirtyChip(dirty) }) {
        WeightedRow {
            SecondaryBtn(
                text = "还原",
                modifier = Modifier.weight(1f),
                enabled = dirty > 0,
            ) { vm.revertAll() }
            PrimaryBtn(
                text = if (dirty > 0) "保存 ($dirty)" else "保存",
                modifier = Modifier.weight(1f),
                enabled = dirty > 0 && !saving,
            ) { vm.saveConf() }
        }
        ColGap(10)
        SecondaryBtn(
            text = "重启守护进程生效",
            modifier = Modifier.fillMaxWidth(),
            enabled = !busy,
        ) { vm.restartDaemon() }
        ColGap(12)
        HintText("配置在守护进程启动时读取，修改后需重启生效。数值会被钳制到合法范围。")
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 配置备份卡（§3.6）
// ─────────────────────────────────────────────────────────────────────────────

@Composable
private fun BackupCard(vm: AppVm) {
    val available by vm.bakAvailable.collectAsStateWithLifecycle()
    val hint by vm.bakHint.collectAsStateWithLifecycle()
    var confirm by remember { mutableStateOf(false) }

    SettingCard(title = "配置备份") {
        CardDesc(
            "安装/升级不会覆盖当前 powerd.conf，新包自带的配置保存在 powerd.conf.bak。" +
                "想回到包内默认值时点下面的按钮，当前配置会另存为 powerd.conf.prev。"
        )
        ColGap(12)
        PrimaryBtn(
            text = "还原为包内配置",
            modifier = Modifier.fillMaxWidth(),
            enabled = available,
        ) { confirm = true }
        if (hint.isNotEmpty()) {
            ColGap(8)
            HintText(hint)
        }
    }

    ConfirmDialog(
        show = confirm,
        text = "用 powerd.conf.bak 覆盖当前配置并重启守护进程？\n当前配置会另存为 powerd.conf.prev",
        onConfirm = {
            confirm = false
            vm.restoreFromBackup {}
        },
        onDismiss = { confirm = false },
    )
}
