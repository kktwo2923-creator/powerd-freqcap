# 自适配动态限频 v1.2.7fix

Magisk / KernelSU / APatch 模块：常态按百分比锁定 CPU 各簇与 GPU 上限以省电降温，
检测到游戏在前台时自动放开到硬件最高频率，退出后按宽限时间复位。
**内置配套 APP（`app/freqcap.apk`），刷入模块时自动安装/升级。**

By Ktwo · v1.2.7fix · 核心为 C++（`bin/powerd`, ARM64）

---

## 1. 本轮变化（v1.2.6）

- **守护进程 C++ 化**：`bin/powerd`（原名 `powerd-core`）统一生命周期、PID/starttime 锁、
  状态发布、频率恢复、AUX / FAS 状态机和**唯一的 sysfs 写入点**；`powerd.sh` 只做参数转发。
- **配置真正生效**：补齐 `CPU_PCT_*` / `GPU_PCT` / `CPU_GOVERNOR` / `SCENE_*` / `GOV_P_*`
  等旧键白名单；安全下限改为按 `daily_cap` 计算，不再顶掉用户配置；AUX 关闭时不再输出 floor 档。
- **GPU 限频落地**：`/sys/class/kgsl/kgsl-3d0/max_gpuclk` 按百分比写入，每轮核对防厂商回写，
  APP 只显示 GPU 型号。
- **日志改 Kin 风格**：`2026-11-10 21:50:45 信息 -> 内容`，首启清理、超 1MB 自动裁剪，
  游戏名单只打印条数不刷包名。
- **WebUI 重构**：限频模式三段按钮（基础/进阶/关闭）+ 辅助调速/场景感知开关 + 切换动画；
  卡片顺序 运行状态 → 限频模式 → … → 运行日志 → 工作原理。
- **调速器内核参数**：新增总开关（**默认关闭**），参数表来自**当前正在运行的调速器**，
  显示值优先取配置（1.2.5 默认 98 / 55 / 1 / 25 ms / 1），`live` 为节点实时值。
- **内置 APP**：模块自带 APP 安装包，刷入即装；开机后台兜底补装/升级。

---

## 2. 安全与权限

- `powerd.conf` 不被 `source` 执行：守护与 WebUI 都按白名单 `KEY=VALUE` 解析，
  配置里写 `$(...)` / `;` 不会变成 root 命令。
- `LOG_FILE` 只允许位于模块目录内且拒绝 `..`（防止日志接口任意文件读、启动清空任意文件）。
- 游戏放权从「666 全用户可写」收紧为「`0660` + group system」，且只放实际使用的节点。
- CPU 节点权限在 chmod 前逐个快照，停止/崩溃后还原。
- `api.sh` 校验调用方 uid，非 root 直接拒绝。

---

## 3. 工作原理

- **常态**：按 `powerd.conf` 的百分比（`CPU_PCT_*` / `GPU_PCT`）计算各 policy 的
  `scaling_max_freq` 与 GPU 上限，吸附频点表后写入；每轮巡检，**只在当前值高于封顶值时压回**。

> **封顶语义：上限，不是绝对值。**
> 系统/厂商调度/省电模式/手动设得更低时一律尊重、不顶回去；停止时只还原
> 「当前值仍等于模块写过的值」的节点。

- **游戏态**：`dumpsys window displays` 解析前台窗口，命中 `games.txt` 即解锁 CPU/GPU 到硬件最高频，
  并把频率/调速器节点放权给系统（`chown 0:1000` + `0660`），让 perfd / fpsgo / ged 等接管；
  前台丢失后按 `GAME_EXIT_GRACE_SEC` 宽限，超时才收回权限并复位。
- **息屏**：解析 `mSleeping` 自动校准背光节点，息屏时拉长间隔、背光 0 时跳过 `dumpsys`。
- **退出/停止**：按启动快照恢复（CPU 上限、调速器、GPU 节点、内核参数），不留残留限制。
- **内核参数**：总开关开启时，按 `GOV_P_<POLICY>_<PARAM>` 写节点，退出时逐项还原。

---

## 4. 文件说明

| 文件 | 说明 |
|---|---|
| `bin/powerd` | C++ 守护进程（ARM64）：探测、限频、游戏判定、AUX/FAS、状态发布、恢复 |
| `powerd.sh` | 参数转发/命令行入口（`start/stop/restart/status/probe`） |
| `service.sh` | 开机入口：日志清理与裁剪、等待 `boot_completed`、后台补装 APP、拉起守护 |
| `powerd.conf` | 配置：百分比、间隔、宽限、场景、调速器内核参数默认值、机型频率表 |
| `games.txt` | 游戏白名单（包名），修改后立即生效 |
| `webroot/` | WebUI（`index.html` + 打包产物 + `api.sh` + `bridge.js` + `modes.js` + `restore.js`） |
| `webroot/api.sh` | WebUI 后端：配置读写、状态、参数表、应用列表、模式切换 |
| `webroot/modes.js` | 限频模式面板 + 内核参数总开关注入（只在配置页生效） |
| `app/freqcap.apk` | 内置 APP（配套 Android 客户端） |
| `deep_sleep.sh` | 深度睡眠守护：熄屏 60 秒 Doze 收口（force-idle deep）、1/5/30/60 分钟复查、掉出即重收口 |
| `dsleep.conf` | 深度睡眠配置：`enable` / `white`（永久豁免，一行一条）/ `push`（临时白名单） |
| `ds_white.txt` | SOC 内置豁免清单（98 行，含中文名）；装机时只给本机已安装的包写 `white=` |
| `ds_labels.txt` | 系统应用中文名兜底表（名单里没写名字的包用它显示） |
| `app/version` / `app/version_name` | 内置 APP 的 versionCode / versionName，用于刷入与开机判重 |
| `customize.sh` | 安装脚本：保留旧配置、合并 games.txt、权限设置、**安装内置 APP** |
| `uninstall.sh` | 卸载钩子：停看门狗再停守护，按快照补做恢复（内置 APP 不自动卸载） |
| `bin/fas-rs` | FAS 帧感知调度（可选接管） |
| `bin/apkicon` / `bin/applabel.dex` | WebUI 应用列表的图标与名称解析 |

---

## 5. 常用命令

```sh
sh /data/adb/modules/powerd_freqcap/powerd.sh status    # 状态
sh /data/adb/modules/powerd_freqcap/powerd.sh stop      # 停止并恢复
sh /data/adb/modules/powerd_freqcap/powerd.sh restart    # 重启守护（应用配置）
sh /data/adb/modules/powerd_freqcap/powerd.sh probe      # 打印探测到的封顶值

# WebUI 后端直调
sh /data/adb/modules/powerd_freqcap/webroot/api.sh conf_get
sh /data/adb/modules/powerd_freqcap/webroot/api.sh gov_tunables
sh /data/adb/modules/powerd_freqcap/webroot/api.sh gov_set policy0 up_threshold 90
```

`powerd.sh stop` 会创建 `pause` 文件阻止看门狗拉起，删除后 30 秒内自动恢复。

---

## 6. APP 与 WebUI

### 内置 APP

- 包名 `com.ktwo.freqcap`，v1.0.2（versionCode 102，R8 压缩 ~6.5 MB）。
- **刷入模块时**：`customize.sh` 读取 `app/version`，设备版本更低或未安装则 `pm install -r -d`。
- **开机兜底**：`service.sh` 在后台比一次版本，落后才补装，不阻塞守护启动。
- **卸载模块不会卸载 APP**，需要自行卸载。

### WebUI

4 个 Tab：首页（运行状态/前台检测/日志）、配置（全局/日用/游戏）、应用、设置。

- 配置页「调速器」下新增 **启用内核参数调整** 开关（默认关闭）；关闭时整块参数折叠区隐藏。
  `GOV_TUNE_ENABLED=0` 时后端直接拒绝 `gov_set`，开关是唯一事实源。
- 参数表跟随**当前运行的调速器**（`scaling_governor`），换 governor 自动换表；
  `value` 为配置值（1.2.5 默认 98 / 55 / 1 / 25000 / 1），`live` 为节点实时值。
- 通过 `bridge.js` 适配 `kernelsu.exec` → `ksu.exec` → `$mmrl.exec` → `magisk.exec`；
  Magisk 官方管理器不提供执行接口，需 KernelSU / APatch / MMRL。

---

## 7. 配置要点（powerd.conf）

| 键 | 说明 |
|---|---|
| `CPU_PCT_BIG/MID2/MID/LITTLE` | 各簇封顶百分比（按硬件最高频） |
| `GPU_PCT` | GPU 封顶百分比 |
| `GPU_BOOST_CONTROL` | 是否同时管住 GPU Boost 下限 |
| `LIMIT_MODE` | `basic` / `advanced` / `off`（APP 与 WebUI 共用） |
| `CPU_GOVERNOR` | 常态调速器；**留空 = 不干预，跟随系统** |
| `GOV_TUNE_ENABLED` | 内核参数总开关，**默认 0** |
| `GOV_P_<POLICY>_<PARAM>` | 内核参数目标值，默认按 v1.2.5（conservative：98/55/1/25000/1） |
| `AUX_*` | 日用辅助调速（不切 governor，只搬 `scaling_max_freq`） |
| `SCENE_*` | 场景化配置（静态/媒体/音乐/社交/阅读/导航/相机等百分比与包名） |
| `GAME_EXIT_GRACE_SEC` | 游戏退到后台的宽限秒数 |
| `HW_CAPS` / `HW_GPU_MAX` | 已知机型硬件最高频，留空自动探测 |

---

## 8. 深度睡眠（移植自 SOC智能限频 V2.2 Beta6）

只做 Doze 收口，不做进程冻结、不改频率与调速器。

```text
熄屏 + 未充电           → 满 20 秒开始守
熄屏满 60 秒             → cmd deviceidle force-idle deep（失败退回 dumpsys 写法）
之后 1 / 5 / 30 / 60 分钟 → 复查 dumpsys deviceidle get deep，掉出 IDLE 立刻重新收口
亮屏 / 插电              → 撤销临时白名单 + unforce（只在本次真的 force 过时才发）
```

- 闹钟：30 分钟内有闹钟不进入（Doze 会把闹钟广播压到维护窗口），60 秒后重试。
- 游戏：`run/status` 里 `game_pkg` 非空（熄屏挂机）时不收口。
- 熄屏判定：背光节点为 0 直接判熄屏；AOD/息屏常亮机型背光不为 0，退回 `dumpsys power`
  的 `mWakefulness`（最多 20 秒问一次）。
- 崩溃/重启后按 `run/ds_snap.conf` 先还原（撤销白名单 + unforce），不留"假深睡"。
- 配置在 `dsleep.conf`：`enable=1` 默认开启；`white=` 永久豁免；`push=` 临时放行。
- WebUI 配置页有「深度睡眠」卡片，APP 配置页有「熄屏进入 Doze」开关。

## 9. 云更新（OTA）

服务端跑在同一台腾讯云服务器上（`https://ktwo.top:8443/ota`），一个后台按项目区分 **kin** 与 **限频**：

```text
后台      https://ktwo.top:8443/buy.html  → 左侧「限频 · 更新」（内嵌 OTA 面板）
          也可直接开 https://ktwo.top:8443/ota/admin?k=ktwo-ota-2024（Basic 账号 ktwo / ktwo-ota-2024）
模块      https://ktwo.top:8443/ota/api/module.json?project=freqcap        （Magisk/KSU 格式）
          https://ktwo.top:8443/ota/api/check?project=freqcap&code=<版本码>
APP       https://ktwo.top:8443/ota/api/check?project=freqcap_app&code=<versionCode>
下载      https://ktwo.top:8443/ota/dl/<project>/<文件名>
```

- 后台可以上传文件、改 `versionCode/versionName/更新说明/强制更新`；`freqcap` 是模块包，`freqcap_app` 是 APP，`kin` 是另一个项目。
- 模块 `module.prop` 的 `updateJson` 指向上面的模块接口，KernelSU / Magisk 的「检查更新」直接可用。
- APP「设置 → 关于 → 检查更新」会拉 `freqcap_app` 的版本，发现新版后可一键下载（校验 md5）并拉起安装器。

## 10. 适配说明

- 支持高通 KGSL 与 MTK Mali 两套 GPU 节点，单位（Hz/kHz/MHz）自动识别。
- 未知 SoC 走自适配：按各 policy 硬件最高频排序分档。
- 调速器参数表按节点实际存在项生成，不同 governor（conservative / walt / schedutil …）
  自动呈现对应的可调项与中文说明。
- 进入游戏：解锁 CPU/GPU 到硬件最高频并放权给系统，模块不再干预。

---

### 安装时清理旧版本残留

刷入本版本时会自动：停掉还在跑的 v1.2.5 shell 守护（它占着 `powerd.lock`，不清会让新 C++ 版报
`daemon already running`）→ 删 `powerd.lock` / `pause` / `state` / `run/` → 删旧命名二进制
（`powerd-core*`）和已废弃的 `system/bin/*.sh`、`action.sh` → 若发现上次异常退出留下的
`powerd.conf.originals`，一并带到新目录，开机由新守护按账本还原被封顶的频率。

### 深度睡眠不再常驻（v1.2.7fix）

`powerd` 每轮读背光节点（AOD 机型退回 `dumpsys power`，最多 20 秒一次）判定亮熄屏：

```text
熄屏满 60 秒 + 未充电 + 非游戏  → fork 出 deep_sleep.sh（DS_ARMED=1，直接收口）
亮屏 / 插电 / 进游戏            → SIGTERM 停掉它，守护自己 unforce + 撤白名单
```

`service.sh` 不再开机拉起深睡守护；`dsleep.conf` 的 `enable` 由 powerd 每 10 秒读一次，开关即时生效。

### 游戏态：前台探测 + 风驰判定（v1.2.7fix）

- `powerd` 自己解析 `dumpsys window displays`（失败退回 `dumpsys activity activities`）拿前台包名，
  每轮一次、套 4 秒超时；结果保留 6 秒，避免 dumpsys 抖动导致游戏态闪断。
  （此前只有 `POWERD_FOREGROUND_PACKAGE` 测试入口，真机根本触发不了游戏态。）
- **游戏态一律不改调速器**：风驰（hmbird/scx）自己会切，系统按游戏策略走；模块只做
  「解锁 CPU/GPU 上限」+「节点放权」，不把 governor 切走，也不切回 powersave/walt/sugov。
- **节点放权**（参考 v1.2.5）：进游戏把 `policy*/scaling_max_freq`、`scaling_min_freq`、
  `scaling_governor` 与 GPU 的 `max_gpuclk`/`min_gpuclk`/`*_pwrlevel` 放宽到 `0666`，
  厂商调度（perfd/fpsgo/ged）uid 各 ROM 不同，收紧到 0660 会让系统改不了频率；
  退出时按 `run/game_perms.saved` 逐条还原（异常退出下次启动自动收回）。
- 日用调速器改动会落账 `run/gov.saved`，被 SIGKILL 后下次启动若发现值还是我们写进去的，就还原。
- CPU/GPU 依旧在进游戏瞬间解锁到硬件最高频。

### 调速器在游戏前后的行为（v1.2.7fix）

```text
常态       按配置的日用调速器（CPU_GOVERNOR）；空 = 不干预
进游戏     有风驰(hmbird/scx/fas-rs) → 不动；没有风驰 → 恢复平台默认（骁龙 walt / 天玑 sug）
游戏中     解锁 + 节点放权 0666 后不再抢写，系统/风驰随便调
退出游戏   先收回权限，再把调速器恢复成配置里的日用调速器（日志：调速器恢复配置值 policy0 walt -> powersave）
```

### SoC 基线档案（借鉴 CSet）

`profiles/<SoC>.toml` 放在模块目录，按 `ro.board.platform` / `ro.soc.model` / `ro.hardware` 匹配
（先试 `<SoC>.toml`，再用每个文件的 `[soc] aliases` 模糊匹配）：

```toml
[soc]
soc = "SM8850"
aliases = ["SM8850", "canoe"]

[policy.policy0]
soft_limit = 2899200          # 日常红线（绝对值），游戏态自动解除
target_loads = "78 1400000:82 2200000:90"
hispeed_freq = 0              # 0 = 抑制跃迁；-1 = 不写
up_rate_limit_us = 2000
down_rate_limit_us = 0
```

- `soft_limit` 与百分比封顶取**更小者**（百分比 100% 时会被压到 soft_limit，实测 3628800 → 2899200）。
- `target_loads` / `hispeed_freq` / `*_rate_limit_us` 写到 `policy*/<当前调速器>/` 或 `policy*/` 下，
  节点不存在就跳过（walt / schedutil / sugov 大多不暴露这些节点，conservative 只暴露阈值类）。
- 开关：`PROFILE_AUTO=1`（默认）、`PROFILE_GOV_PARAMS=1`（默认）、`PROFILE_DIR`（空=模块目录/profiles）。

## 12. 更新日志

- **v1.2.6**：游戏态先解锁（CPU/GPU 满频，不论 auto/system/fas）、配置页新增「深度睡眠」子页、C++ 核心、配置生效修复、GPU 限频、日志改造、WebUI 限频模式卡片、
  内核参数总开关（跟随当前调速器、显示配置值）、**内置 APP 并自动安装**、
  游戏态解锁 CPU/GPU 且不接管调速器、调速器写入 chmod 兜底（MTK 0444 节点）、
  APP 全新图标（动态流线 + 左上 NEW 斜旗）、**移植深度睡眠（Doze 收口）**。
- **v1.2.5**：Shell 守护 + WebUI 内核参数卡片（conservative 默认值）。
- **v1.2.3**：配置白名单解析、日志路径限制、游戏放权权限收紧。
- **v1.2.2**：应用列表缓存与图标解析。
