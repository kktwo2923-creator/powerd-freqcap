# 自适配动态限频 v1.3.2

Magisk / KernelSU / APatch 模块：常态按百分比锁定 CPU 各簇与 GPU 上限以省电降温，
检测到游戏在前台时自动放开到硬件最高频率，退出后按宽限时间复位。
**内置配套 APP（`app/freqcap.apk`），刷入模块时自动安装/升级。**

By Ktwo · v1.3.2 · 默认 C++ 引擎（`bin/powerd`, ARM64），可切脚本引擎（`shell/powerd.sh`）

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
- 游戏放权从「666 全用户可写」收紧为「`0666` + group system」，且只放实际使用的节点。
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
  并把频率/调速器节点放权给系统（`chown 0:1000` + `0666`），让 perfd / fpsgo / ged 等接管；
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
          管理入口、Basic 账号与令牌另存于部署文档，**不写进模块包**（模块会被所有人下载）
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
  厂商调度（perfd/fpsgo/ged）uid 各 ROM 不同，按需收紧到更小权限 会让系统改不了频率；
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
- **两个运行引擎共用这份 profiles**：C++ 引擎与脚本引擎解析同一套 toml、同一条 `soft_limit` 红线语义，
  切引擎不会改变限频效果（v1.2.9 起脚本引擎补齐，此前脚本侧没有基线）。

### 运行引擎切换（v1.2.9 起功能对齐）

APP「设置 → 运行引擎」或 WebUI 顶部都能切，写 `powerd.conf` 的 `ENGINE`：

| 值 | 实现 | 说明 |
|---|---|---|
| `bin`（默认） | `bin/powerd`（C++ 常驻） | 响应快、参数最全；内存占用略高 |
| `sh` | `shell/powerd.sh`（sh 巡检） | 省内存、对老设备兼容好；逻辑等价 |

两者在**限频效果上一致**：场景名单、深度睡眠、调速器参数（`GOV_TUNE_ENABLED` / `GOV_P_POLICY*`）、
SoC 基线、FAS 帧感知、CPU 上限巡检、GPU 下限维护都实现了。差别只在实现方式与开销。
切换会重启守护进程，期间约 5~15 秒不施加限频。

## 12. 更新日志

### v1.3.2（前台检测合并 / 场景即时 / 深睡修复）
- **fgd 合并进 powerd**：只保留一个前台检测进程；`run/app_fg` 由 powerd 直接写，
  App / 二进制引擎 / 脚本引擎都读同一份，不再出现“App 检测到 A、模块判定 B”。
- **场景配置即时生效**：`api.sh` 写 `SCENE_*` / 场景名单后自动 SIGHUP，不再需要重启守护；
  `status.scene` 输出真实场景名（social/media/...），App 与模块显示一致。
- **状态延迟降低**：前台检测 0.5 秒一轮、powerd 采样 0.5 秒、`SCENE_MIN_DWELL_SEC=0`、
  App 状态轮询 1 秒；切应用约 1–2 秒更新。
- **深睡脚本 v2**：收口后 inotifyd/logcat 事件等待（不再 15 秒轮询），首次复查 1 分钟，
  之后 1/5/30/60 分钟；退出冷却 120 秒；修复 AOD 机型把“熄屏常亮”误判成亮屏。
- 修复 `find_core_pids()` 按路径子串匹配 powerd：模块目录 `powerd_freqcap` 会把 fgd
  误判为 powerd，导致 fgd 运行时 powerd 起不来。
- 新增配置：`AUX_SAMPLE_MS`（默认 500）、`SCENE_MIN_DWELL_SEC` 允许 0。
- 内置 APP 升级到 **1.0.6 / versionCode 109**（无无障碍，只读 `run/app_fg`，状态轮询 1 秒）。

### v1.3.1（GPU 上限真正生效 — 关键）
现象：配置的 GPU 上限（例如 38% ≈ 422MHz）在退出游戏后回不去，节点一直显示 461/1050/最高档。

根因：**kgsl 有两套上限，模块只写了一个**。

| 节点 | 作用 | 之前的状态 |
|---|---|---|
| `max_gpuclk` | 频率上限 | 模块会写，但系统 2 秒就改回 |
| `max_pwrlevel` | **档位上限，0 = 最高档** | **系统一直设 0（允许跑满），模块从没写过** |

`pwrlevel` 才是真正的天花板。实测本机频率表：`0=1200MHz … 10=461 11=422 … 17=160`，
系统每次把 `max_pwrlevel` 设成 0，就能把频率顶回任意高位 —— 模块压回 422 只是徒劳。

**证据**：停掉守护后手动写 422，系统 2 秒内改回 461；手动写 `max_pwrlevel=11` 后，
实际频率 `gpuclk` 峰值只有 222MHz，再没超过 422。

修复：
- **C++ 引擎**：`GpuDevice` 增加 `max_pwrlevel_path` 并探测；`GpuCapExecutor::write()`
  在写频率之前先写档位（档位索引 = 目标频率在降序频率表里的位置），且不受
  `current == value` 短路影响 —— 频率没变但档位被系统放开时也能纠回来。
- **脚本引擎**：`write_gpu()` 同样改为先锁档位再写频率（原来只在频率写失败时才试 pwrlevel）；
  新增 `patrol_gpu_max()` 每轮守卫；`sleep_aux` 在 AUX 未启用时也从一次睡满改成按 0.5 秒醒来守上限。

实测（真游戏 `com.tencent.tmgp.cod` 进出）：

| 场景 | `max_pwrlevel=11` | `max_clock_mhz=422` |
|---|---|---|
| 常态 | 15/15 | 14/15 |
| 退出游戏后 | **15/15** | 11/15 |

档位锁死后实际频率不会超过 422；`max_clock_mhz` 显示值仍会和系统拉锯（它只是软件上限）。

### v1.3.0（汇总 1.2.10 ~ 1.2.13 的全部修复）

这一版没有新功能，是把 1.2.10 ~ 1.2.13 的修复合成一个正式版，并补掉静态审查里剩下的 P1。

**限频正确性**
- 退出游戏后 GPU/CPU 不回退（1.2.11）：`GAME_KEEP_BG` 默认关；
  `detect_bg_game_pkg` 不再把 `com.xxx:unity` 这类子进程当成游戏主进程；
  `GAME_BG_OOM_MAX` 改为 200（PERCEPTIBLE）。
- **GPU 最小频率**（1.2.13）：下限巡检压回的目标从「频率表最低档」改为
  「模块启动时读到的原值」，退出时也恢复原值。原来会把厂商默认的 300MHz 压到 160MHz。
- **升级不再中断频率还原**（1.3.0）：升级时原来 SIGTERM 只等 2 秒就 SIGKILL，
  而旧守护逐个恢复节点要 10 秒以上，清理被打断 → 升级完频率停在封顶值；
  随后还会 `rm` 掉账本，彻底丢失还原依据。现在轮询等待最多 20 秒，账本保留。

**稳定性**
- 重启风暴 / 双实例 / 看门狗不跑（1.2.10）。
- `cmd_restart` 不会再拿失效的 lock PID 去 kill 无关进程（1.3.0，P1）；
  重启结果的 pid 校验也改用同一口径。
- SIGKILL 后陈旧 lock 不再挡住新实例；重启加互斥锁。
- 看门狗单实例改 `mkdir` 原子锁 + cmdline 校验（PID 复用不再导致「整机没有看门狗」）。
- WebUI「读取状态失败」（1.2.12）：`conf_get` 从 70 次 fork（约 3 秒）改为一次 awk（<100ms）。
- 脚本引擎 `powerd.sh restart` 会真正重启；启动不再清空日志。

**安全**
- README 移除 OTA 后台明文账号与令牌。
- 升级迁移只在值等于旧默认时才改，不覆盖用户手调值。

> ⚠️ 旧 README 里的 OTA 后台密码已随 1.2.7~1.2.12 的模块包公开，**请务必更换**。

### v1.2.13（GPU 下限基准 / 重启误杀 / 安全）
- **GPU 最小频率被压到硬件最低档**：`GpuMinPatrol` 压回的目标是 `hardware_min`（频率表最低，
  例如 160MHz），而厂商默认下限可能是 300MHz —— 看起来就像「GPU 最小频率」设错了。
  现在压回**模块启动时读到的原值**（`gpu.original_min`），退出时也把下限恢复成原值，
  避免热更新后「下次启动读到的原值」被上一次的压回污染。shell 引擎同步（`GPU_MIN_TARGET`）。
  日志改为 `硬件最低 XMHz · 压回目标 YMHz（启动时读到的值）`。
- **`cmd_restart` 会拿失效的 lock PID 去 kill**（安全）：`_daemon_pid` 原来只判 lock 里是数字就返回，
  不复核存活与 starttime。PID 被复用时会对**无关进程**发 SIGTERM、20 秒后 SIGKILL，
  而真正的守护没被杀，重启空转。现在与 `_daemon_alive` 同口径（`/proc` 存在 + starttime 一致），
  否则回落 `pidof powerd` / cmdline 匹配 `shell/powerd.sh`；发信号前再校验一次 cmdline。
  重启成功后的 pid 校验也改用同一口径，不再把「别人的进程还活着」当成重启成功。
- **SIGKILL 后留下陈旧 lock 导致新实例起不来**：清 lock 改为只看「lock 里那个 pid 还在不在」，
  不再用心跳（kill -9 后 `run/status` 的 mtime 还在 15s 窗口内，会误判「仍在跑」）。
- **看门狗 PID 复用导致整机没有看门狗**：`service.sh` / `_ensure_watchdog` / `watchdog.sh`
  单实例检查全部加 cmdline 校验，单实例改用 `mkdir` 原子锁（原来先读后写，可能起两个）。
- **`GAME_BG_OOM_MAX` 语义修正**：100 其实是 VISIBLE 档（PERCEPTIBLE 才是 200），
  阈值改为 200 并统一 `>=` 口径；子进程 `adj > 100` 规则这才真正生效。
- **升级迁移不再覆盖用户手调值**：只在 `GAME_KEEP_BG=1` / `GAME_BG_OOM_MAX=900`（旧默认）时才迁移。
- **脚本引擎 `powerd.sh restart` 只停不起**：现在会 stop → sleep → start。
- **脚本引擎启动不再清空日志**（原来 `: > $LOG_FILE`，重启后就查不到上一次的崩溃原因）。
- **README 移除 OTA 后台明文账号与令牌**（安全）。
- README 权限说明统一为实际实现（`0666`）。

### v1.2.12（WebUI「读取状态失败」）
WebUI 的日志面板同时拉 `status` 和 `log`，任一失败就提示「读取状态失败」。真正的瓶颈是
**`conf_get` 每次要 1.5~3 秒**：

- `cmd_conf_get` 对 70 个配置键**各 fork 一次** `_conf_read`（每次都重新读整份 conf）
- `ensure_conf_keys` 同样对 70 个键**各 fork 一次** `grep -q`

两者叠加约 140 次 fork，在 Android 上就是 3 秒左右。WebUI 首页再把它和 `status`
放进同一个 `Promise.all`，很容易撞上 KernelSU exec 的 20 秒超时。

改为：`ensure_conf_keys` 用一次 awk 求出缺失键集合，`cmd_conf_get` 用一次 awk
直接生成 JSON（解析规则与 `_conf_read` 完全一致：跳注释、`=` 前为键、成对引号优先、
否则截掉 ` #` 行内注释、同键取首次出现）。实测 **3 秒 → <100ms**，63 个键的值逐项比对无差异。

另外：
- `ensure_conf_keys` 的默认值表里 `GAME_KEEP_BG` / `GAME_BG_OOM_MAX` 还是旧值
  （1 / 900），会让缺键的老配置被补回有问题的默认值，现改为 0 / 100。
- 补上 `GAME_KEEP_VISIBLE` / `GAME_KEEP_BG` / `GAME_BG_OOM_MAX` 的写入校验。

### v1.2.11（退出游戏后频率不回退 — 严重）
现象：玩游戏时 GPU 从 300-410 放开到 300-1105，退出游戏后**再也不回退**，CPU 同理，
限频等于完全失效。

根因在「游戏态怎么算还在」的兜底判定上，两处叠加：

- **`GAME_KEEP_BG` 默认开启**（`=1`）：只要游戏进程还在后台活着就算游戏态。
  但游戏退出后进程往往长期驻留，`oom_score_adj` 在内存充裕的机器上可以一直是
  0~100，永远够不到 `GAME_BG_OOM_MAX=900` 的「已 cached」阈值 —— 于是永远退不出
  游戏态，CPU/GPU 一直停在解锁后的最高频。改用 `GAME_KEEP_VISIBLE`（按窗口可见性）
  覆盖小窗/分屏需求，这个进程级兜底默认关闭。
- **子进程被当成游戏主进程**：`detect_bg_game_pkg` 会把 `com.xxx:unity`、`:remote`
  这类子进程剥掉 `:后缀` 归到包名上。主进程被回收后子进程常常残留、adj 还很低，
  于是「主进程都没了游戏还算在跑」。现在子进程只认 `adj <= 100`（可感知及以上）。
- `GAME_BG_OOM_MAX` 默认 900 → 100（可感知档）。
- 升级迁移：版本 < 1299 的旧配置里 `GAME_KEEP_BG=1` 会自动改成 0（原值在
  `powerd.conf.prev`）。

实测：进游戏 GPU 422 → 1200，退出后 **4 秒**回到 422，`state` 回落 `normal`。

### v1.2.10（重启风暴 / 双实例 / 看门狗）
有人反馈日志里 powerd 被反复重启十来次，末尾连续刷
`powerd: daemon already running or lock unavailable`。根因是三个问题叠加：

- **`cmd_restart` 的存活判定口径和别处不一致**：它自己算一遍、只认 `powerd.lock/pid`
  里的 starttime；`mode_get` / 看门狗却走 `_daemon_alive()`（多 pidof 与心跳兜底）。
  两者一旦不一致（旧版本写过 lock、模块热更新残留、C++ 换实现），重启就
  判定「没在跑」→ 不 kill 旧实例 → 删掉 lock/pid → 起新实例撞上旧实例的锁
  → `already running`。旧实例始终不被杀，于是每次点重启只是刷一行日志。
  现在 `cmd_restart` 统一走 `_daemon_alive()` / `_daemon_pid()`。
- **无条件 `rm -f powerd.lock/pid` 会造成双实例**：C++ 的判重完全靠这个文件
  （`O_EXCL` 创建，**不是 flock**）。并发重启时删掉的是另一个活实例的锁，
  结果两个 powerd 同时跑，而且那个活实例从此失去锁，任何一次 start 都能再起一个。
  现在只在确认没有存活实例时才清。
- **重启加了互斥锁**：连点重启 / WebUI 与 APP 同时下发时，后一个直接返回
  「已有重启在进行」，不再互相踩。
- **`engine_set` 引擎没变不再重启**：原先 `[ "$cur" = "$want" ] && _daemon_alive`
  条件里只要 `_daemon_alive` 为假就整轮 restart，用户点同一个引擎会白掉一次限频。
- **看门狗自愈**：`service.sh` 起的看门狗在某些管理器下会静默失败（会话清理），
  结果守护挂了没人拉起。现在 `service.sh` 启动后立即校验，`mode_get` 里另有
  `_ensure_watchdog()`（60 秒节流）兜底，用户只要打开一次 WebUI/APP 就会补上。
- C++ 配置白名单登记 `ENGINE`，消除每次启动一行
  「忽略白名单外配置键 ENGINE」的噪音（该键只由 `powerd.sh` 分发器消费）。

### v1.2.9fix（WebUI 布局修复）
- **模式卡片错位**：`modes.js` 的 `build()` 在 React 还没渲染出卡片时会退化到 `#root`，
  而 `#root` 是 `display:flex` 横排容器，卡片就被挂成 `.container` 右边的第二列 ——
  表现为「主内容被挤到左边裁切 + 右侧卡片内文字换行挤爆」。
  修法：没有真实兄弟卡片就等下一轮 tick 再挂；另加 `placeCard()` 自愈，已错位的用户刷新即恢复。
- **状态自相矛盾**：顶部徽章显示「工作中」而模式卡片显示「未运行」。
  `status` 快速路径只看 `/proc/<pid>` 存在就判活，不复核 lock 里的 starttime，
  PID 被复用时会误报；现已与 `_daemon_alive()` 同口径。
- 提高模式/引擎状态小字对比度（`opacity .55 → .68`）。
- 删掉一条没有选择器的孤儿 CSS 规则（`border:1px solid…}`，浏览器本就丢弃）。
- 新增回归测试 `webui/test_layout.js`（覆盖未渲染时不挂载、挂载位置、错位自愈、正常时不折腾）。

### v1.2.9
- **脚本引擎补齐 SoC 基线**：此前 `profiles/<SoC>.toml` 只有 C++ 引擎读，脚本引擎完全忽略。
  现在脚本侧实现同源解析（`<SoC>.toml` 精确匹配 + `[soc] aliases` 兜底、大小写不敏感），
  `soft_limit` 同样作为日常红线与百分比封顶取更小者、游戏态自动解除；
  `target_loads` / `hispeed_freq` / `*_rate_limit_us` 同样写入 `policy*/<调速器>/`，节点不存在跳过。
  实测把日用百分比拉到 90% 后，policy6 从 4070400 被压到红线 2668800。
- **脚本引擎补上 interactive 场景档**（`SCENE_INTERACTIVE_PCT`，默认 75），与 C++ 的
  `SCENE_INTERACTIVE_PCT` 对齐（该档在日常百分比更保守时不会生效，属名义一致）。
- **修正引擎说明文案**：之前写「脚本引擎不支持深度睡眠、调速器参数、SoC 基线」，
  实际前两项 v1.2.8 就已补齐，现在第三项也补齐，两个引擎在限频效果上一致。
- 新增配置项：`SCENE_INTERACTIVE_PCT`、`PROFILE_AUTO`、`PROFILE_GOV_PARAMS`。

### v1.2.8fix
- 修复 APP 内「检查更新」提示更新失败：Manifest 缺 `REQUEST_INSTALL_PACKAGES` 权限，
  拉起系统安装器被拒。补权限，并改为优先 root 静默安装（`pm install -r -d`），
  失败才回退系统安装器。内置 APP 升级到 1.0.4。


- **v1.2.6**：游戏态先解锁（CPU/GPU 满频，不论 auto/system/fas）、配置页新增「深度睡眠」子页、C++ 核心、配置生效修复、GPU 限频、日志改造、WebUI 限频模式卡片、
  内核参数总开关（跟随当前调速器、显示配置值）、**内置 APP 并自动安装**、
  游戏态解锁 CPU/GPU 且不接管调速器、调速器写入 chmod 兜底（MTK 0444 节点）、
  APP 全新图标（动态流线 + 左上 NEW 斜旗）、**移植深度睡眠（Doze 收口）**。
- **v1.2.5**：Shell 守护 + WebUI 内核参数卡片（conservative 默认值）。
- **v1.2.3**：配置白名单解析、日志路径限制、游戏放权权限收紧。
- **v1.2.2**：应用列表缓存与图标解析。
