# 规划：前台检测修正（小窗 / 画中画 / 分屏）与场景化配置生效提示

> 日期：2026-11-15
> 工程：`/root/freqcap`（`com.ktwo.freqcap`）
> 参考：`/root/rq_src`（若晴 V11.14 的 `dumpsys activity` 解析）、`/tmp/kin-src`（Kin 的 cpuset 快路径）
> 方法：`to-spec` 本地模式 → `implement` + `tdd` → `code-review` 人工自查

## 1. Problem Statement

用户开小窗（画中画 / 自由窗口 / 分屏）后，App 的「前台检测」会跳到小窗所属应用，而不是底下全屏应用；场景化配置因此看起来“没有用”：

1. 现有 `Detect` 先读 `dumpsys window displays` 的 `mCurrentFocus`，小窗获得焦点时它就是小窗应用。
2. 回退到 `dumpsys activity activities` 时，`mResumedActivity` 与小窗任务没有区分，仍可能选中小窗。
3. 没有按显示（Display #0）过滤，折叠屏/副屏会串。
4. 没有识别 `mode=pinned/freeform`，也没有把“小窗”状态告诉 UI。
5. 场景配置只在进阶模式显示，但页面没有明确提示“基础限频/场景开关关闭时不生效”。

## 2. Solution

- **检测主路径改为 `dumpsys activity activities`**（若晴做法）：只看 Display #0，优先 `topResumedActivity`；用 `Task{... mode=...}` 识别 `fullscreen / multi-window / freeform / pinned`，小窗任务降权，全屏应用优先。
- **加入 Kin 的 cpuset 快路径**：`/dev/cpuset/top-app/tasks` 映射到包名；只有一个包时才直接采用，多个包（分屏/小窗）交给 activity 解析，避免 `tail -1` 选错。
- **window 只做兜底**：`mFocusedApp` 优先于 `mCurrentFocus`，且在小窗包上降权。
- **app_fg 仍按单次 su 写回**：设备侧用 `topResumedActivity` 优先生成，模块若支持可直接复用；App 侧解析出更准确结果时，仅在包名变化时补写一次。
- **UI 明确状态**：前台卡片显示“来源 activity/window/cpuset”和“小窗”标记；场景页在基础模式/场景开关关闭时显示不会生效的提示。
- **场景名单加载重试**：`scenePkgsGet` 首次失败自动重试一次，避免一直“待判定”。

## 3. 任务分解

### D1 检测解析器 — ✅ 已完成

**交付**：小窗叠在全屏上时选全屏；只有小窗时选小窗并标记 `isPip`；副屏不串；systemui 忽略。

**验收**

- [ ] `topResumedActivity` 全屏 → 选它，即使 `mCurrentFocus` 是别的小窗。
- [ ] `topResumedActivity` 属于 `mode=pinned` → 降权，改选全屏 task。
- [ ] 只有 `mode=pinned` 任务 → 返回小窗包，`isPip=true`。
- [ ] `Display #1` 上的游戏不影响 `Display #0` 的结果。
- [ ] cpuset 只有 1 个包时才采用；多个包不猜。
- [ ] 解析器有 JVM 单测，不需要真机。

### D2 场景生效提示与名单重试 — ✅ 已完成

**交付**：场景页明确告诉用户“当前不会生效”的原因；名单加载失败自动重试。

**验收**

- [ ] 基础模式或 `SCENE_ENABLED=0` 时，场景卡片显示提示。
- [ ] `scenePkgsGet` 首次失败后 1.2 s 重试一次。
- [ ] 不改模块协议，不新增 `api.sh` 子命令。

### D3 测试与构建 — ✅ 已完成

**交付**：单测通过；Release APK 重新签名产出。

**验收**

- [ ] `:app:testDebugUnitTest` 通过。
- [ ] `:app:assembleRelease` 成功，输出 `app-release.apk`。
- [ ] `deliver.sh` 复制到工作区并打印 sha256。

## 4. Out of Scope

- **模块二进制 v1.2.9 不读取 `run/app_fg`**：它自己用 `dumpsys window displays` 的 `mCurrentFocus` 检测，小窗场景仍会错；要彻底修复需要模块重新编译（本次只能把 App 侧与协议准备好）。
- 模块 `SCENE_*` 的实际限频策略（`SceneLimiter`）不在本仓库。
- 分屏下“两个应用都算前台”的多场景策略；本次只保证选当前聚焦的全屏/主任务。

## 5. 测试与验证

- 单测：用固定 `dumpsys` 文本覆盖小窗叠全屏、只有小窗、分屏、副屏、systemui、空输出。
- 手工：开视频小窗叠在微信上 → 前台卡片应显示微信；关小窗 → 仍显示微信；只有小窗时显示小窗应用并标“小窗”。
- 构建：Debug 单测 + Release 打包。

## 6. 风险

| 风险 | 处理 |
|---|---|
| 不同 ROM 的 `dumpsys activity` 字段差异 | 多级回退：topResumed → Resumed → task → window → cpuset；解析失败保留上一次检测结果 |
| `dumpsys activity` 比 window 慢 | 加 `-t 2` 超时；3 秒轮询一次；只在包名变化时补写 app_fg |
| 模块不读 app_fg | 文档明确；后续模块版本接入即可 |


---

## 7. 执行记录（2026-11-15）

- `data/Detect.kt` 重写：activity（Display #0 / topResumed / task mode）为主，window 兜底，cpuset 仅唯一包时采用；小窗任务降权，只有小窗时返回 `isPip=true`。
- `ui/AppVm.kt`：`FgState` 增加 `isPip/displayId`；`loadScene()` 失败自动重试一次。
- `ui/screens/HomeScreen.kt`：前台卡片显示“· 小窗”。
- `ui/screens/AuxScene.kt`：场景开关关闭时提示“比例不会参与限频”。
- 单测：`DetectParseTest` 7 项 + `DetectGeometryTest` 4 项通过（小窗叠全屏、仅小窗、副屏、分屏、window 兜底、systemui、cpuset、窗口可见面积）。
- 真机验证（OnePlus PLK110 / Android 17）：Minis 小窗浮在 freqcap 上时，旧版前台卡片显示 `com.openminis.app`；新版显示 `com.ktwo.freqcap`，小窗不再抢前台。
- 构建：`:app:assembleRelease` 成功；产物 `app/build/outputs/apk/release/app-release.apk`，6,374,237 B，sha256 `82b65ad515a11f2b7ab0908dca192594eab50928ef196721fa8453290ae7684c`。

### 已知限制

- 设备上实际安装的是模块 v1.3.1（versionCode 1303）；其 `bin/powerd` 中未找到 `app_fg` 字样
  （`grep -a -c app_fg` 返回 0），说明仍未接入 App 写的 `run/app_fg`。
- 参考模块包 v1.2.9 的二进制，检测命令是
  `dumpsys activity activities | grep -m3 -E 'mResumedActivity|mFocusedApp'` 和
  `dumpsys window displays | grep -m3 -E 'mCurrentFocus|mFocusedApp'`，没有 `topResumedActivity`、
  Display #0、`mode=pinned` 判断；v1.3.1 未在设备上逐条提取（设备无 `strings`），但“未接 app_fg”这一点相同。
  因此实际限频的小窗判定仍可能错，需要模块重新编译接入 `run/app_fg`（或改用 `topResumedActivity` + task mode）。
- 本次已把 App 侧协议与解析准备好；模块接入后即可生效。


---

## 8. 性能与无障碍直推（2026-11-15 追加）

### 8.1 真机耗时定位

分段实测（OnePlus PLK110 / Android 17）：

| 段 | 耗时 |
|---|---|
| `dumpsys activity activities` + grep | ~152 ms |
| `dumpsys window displays` + grep | ~46 ms |
| `dumpsys window windows` + grep | ~183 ms |
| **cpuset 逐 pid 循环** | **~7,264 ms** ← 卡顿元凶 |
| 合计（移除 cpuset 前） | ~7,645 ms |

`/dev/cpuset/top-app/tasks` 在本机有上千个 pid，原 Kin 式 `for p in ... tr/awk` 每个 pid 至少 fork 两次，导致单次检测 7 秒。已从主链路移除，检测降到 **~292 ms**。

### 8.2 轮询与事件

- 无无障碍：亮屏 600 ms 轮询 → 实际刷新约 0.9 s；熄屏 3 s。
- 有无障碍：`TYPE_WINDOW_STATE_CHANGED` / `TYPE_WINDOWS_CHANGED` → 100 ms 合并 → 立即检测，约 **0.4 s**；轮询降为 2 s 兜底。
- 新增 `FgAccessibilityService`（`canRetrieveWindowContent=false`，只收窗口事件，不读屏幕内容）。
- 真机已启用并确认绑定：
  `dumpsys accessibility` → `Bound services: 前台检测辅助, eventTypes=[TYPE_WINDOW_STATE_CHANGED, TYPE_WINDOWS_CHANGED], notificationTimeout=80`。

### 8.3 是否需要 daemon

标准 Android 由系统绑定无障碍服务，不需要额外 daemon 进程。只有 OEM 会主动杀无障碍服务时，才需要前台服务/守护进程保活；当前设备未出现该问题，暂不引入。


---

## 9. 改为独立 daemon（2026-11-15 最终方案）

### 9.1 架构

```
fgd（静态 ARM64，root，service.d 开机启动）
  → 每 900ms 读 dumpsys activity/window，按 Display #0 + topResumed + 可见面积选包
  → 原子写 <模块>/run/app_fg：epoch pkg sleeping

powerd（模块自带 daemon）
  → powerd.sh 里 export LD_PRELOAD=<模块>/libfgshim.so
  → libfgshim.so 覆盖 getenv("POWERD_FOREGROUND_PACKAGE")
  → 每次读取 app_fg，4 秒内新鲜就返回包名，powerd 不再跑自己的 dumpsys
  → 游戏/场景判定与 App 完全一致

App（可选的 UI）
  → 不再申请无障碍；Detect 先读 app_fg，3 秒内新鲜直接返回（~100ms）
  → fgd 不在时回退 dumpsys 并自行写 app_fg
```

参考：`https://github.com/Itosang/BatteryRecorder` 的 root-only 思路（`IActivityTaskManager.getFocusedRootTaskInfo` + `TaskInfo.bounds` 小窗判定）。本机 fgd 用等价的 dumpsys + 窗口几何实现，不依赖隐藏 API / Xposed / 无障碍。

### 9.2 真机验证

- App 前台检测来源显示 `daemon`，耗时 **~100ms**（此前 7.6s）。
- fgd 写入 `com.tencent.tmgp.cod` 后，powerd 日志：`进入游戏态：com.tencent.tmgp.cod`、`游戏放权...`。
- fgd 写回 `com.openminis.app` 后，宽限 10s 到点：`离开游戏态：恢复日用封顶`。
- `api.sh status` 返回 `alive:1, pid:10059, state:normal`；看门狗、fgd、powerd 均在运行。

### 9.3 模块侧落盘文件

| 文件 | 作用 |
|---|---|
| `<模块>/fgd` | 独立前台守护（静态 ARM64） |
| `<模块>/libfgshim.so` | getenv 转发，读 app_fg |
| `<模块>/powerd.sh` | 增加 `export LD_PRELOAD=.../libfgshim.so`（原文件备份 `powerd.sh.orig`） |
| `<模块>/shell/powerd.sh` | 脚本引擎 `refresh_foreground()` 优先读 app_fg（原文件备份 `shell/powerd.sh.orig`） |
| `<模块>/powerd.lock/` | 预建目录，规避 daemon 首次 mkdir 失败 |
| `/data/adb/service.d/zz_freqcap_fgd.sh` | 开机拉起 fgd |

### 9.4 App

- 已移除 `FgAccessibilityService` 与无障碍设置入口；升级后系统自动把该服务从已启用列表移除（真机确认）。
- `Detect.foreground()` 增加 `@@DAEMON@@` 快路径；App 不再在退到后台时删除 `app_fg`（由 fgd 维护）。
- 最新 APK：`2763bf809d1d2e8095e55aa884bea35b88550c1bcf645c0f194035e269895963`。


### 9.5 脚本引擎（ENGINE=sh）

`shell/powerd.sh` 的 `refresh_foreground()` 已加 app_fg 快路径：

- app_fg 4 秒内新鲜 → 直接 `FG_APPS=<pkg>`，不再跑 `probe_window_dump`；
- 过期 → 回退原来的 `dumpsys window` 解析。

真机验证：切到 `ENGINE=sh` 后写入 `com.tencent.tmgp.cod`，日志出现
`游戏前台进入: com.tencent.tmgp.cod`，`api.sh status` 返回 `state=game`；切回 `bin` 正常。


### 9.6 进程合并（2026-11-15 追加）

- 原 fgd 每轮 3 组 `dumpsys | grep`，会短暂产生 9 个进程；现改为 **一次 `dumpsys window`**：
  焦点、`mSleeping`、全部窗口 Frame 都在同一份输出里（~96 KB），C 里用 `fork/execv` 直接读管道，
  不再经过 `sh -c` 和 `grep`。
- 每轮只剩 **1 个短命 `dumpsys`**；常驻仍是 `powerd`（模块原）+ `watchdog.sh`（模块原）+ `fgd`（新增）。
- 显示尺寸用 `wm size` 每 60 秒缓存一次，不再每轮查。
- 真机采样：`fgd`/`powerd` 各 1 个，`grep` 为采样命令自身；没有 fgd 的 `sh` 子进程。


---

## 10. 场景配置不生效的根因与统一（2026-11-15 最终）

### 10.1 根因（全部实测确认）

1. **`api.sh` 写完配置不通知守护**：`conf_set SCENE_*` / `scene_pkg_add` 只改文件，
   `powerd` 仍在用启动时的旧参数/旧名单，必须手动重启才生效。
2. **`status.scene` 只输出 `active/interactive`**：源码 `st.scene = scene.active() ? "active" : "interactive"`，
   App 的 `Fmt.sceneSuffix` 不认识 `active`，显示成“日用”，和 App 自己算的“社交/视频”永远不一致。
3. **两条独立的检测链**：App 读自己的 dumpsys，模块读自己的 dumpsys（且只有 `mCurrentFocus`），
   小窗/焦点不同就得出不同包名。
4. **轮询抖动会重置场景驻留**：`run/app_fg` 被非原子写或瞬时读空时，`SceneLimiter::observe("")`
   立即回到 static，场景永远攒不够 `SCENE_MIN_DWELL_SEC`。
5. **`SCENE_NAV_PCT` 键名不一致**：源码 SIGHUP 只读 `SCENE_NAVIGATION_PCT`，漏了实际写的 `SCENE_NAV_PCT`。

### 10.2 修改

| 层 | 修改 |
|---|---|
| `powerd` 源码 `src/main.cpp` | 新增 `read_app_fg()` / `write_app_fg()`：每轮优先读 `run/app_fg`；文件缺失/过期才自己探测，并把结果补写回去；前台读空时保留上次结果 6 秒；`st.scene` 改为真实场景名；SIGHUP 同时读 `SCENE_NAV_PCT`；新增“前台应用”变化日志 |
| `webroot/api.sh` | 新增 `notify_reload()`；`conf_set`（SCENE_/AUX_/FAS_/TOP_SHAVE/GAME_/LIMIT_MODE）与 `scene_pkg_add/del` 写盘后对 bin 引擎发 `SIGHUP`；脚本引擎跳过（无 HUP 处理）；`SCENE_MIN_DWELL_SEC` 默认 3 |
| `shell/powerd.sh` | `refresh_foreground()` 优先读 `run/app_fg`（4 秒有效），过期才 dumpsys |
| `fgd.c` | 焦点候选分数 120/110（高于普通窗口），`mObscured=true` 不算可见；一次 `dumpsys window` 取全部信息；App/模块共用 |
| App `Detect.kt` | **只读** `run/app_fg`，不再自己 dumpsys；App 与 bin/sh 引擎完全同源 |
| App 场景页 | `SCENE_MIN_DWELL_SEC` 默认 3；说明改为“由模块守护统一检测” |

### 10.3 实测

- `conf_set SCENE_MIN_DWELL_SEC 3` → 立即 `收到 SIGHUP，重新加载配置`（无需重启）。
- 打开 B 站 4 秒：`app_fg=tv.danmaku.bili`，`status.scene=media`。
- 切到微信后：`app_fg=com.tencent.mm`，`status.scene=social`（约 4–8 秒，含 1 秒驻留 + 2 秒轮询）。
- 新增 `SCENE_SOCIAL_PKGS` 包后 `scene_pkg_add` 立即 HUP；写入该包，场景变 `social`，删除后恢复。
- App 前台卡片来源 `daemon`，与 `status.scene` 显示一致（社交/视频等）。

### 10.4 产物

- App：`f8478dce3627451a14f9da2a1bb980da76f7c0ba7425c5d165fb6162a0afe644`
- powerd：`/var/minis/workspace/freqcap/out/powerd-1.3.1-appfg`（静态 ARM64，源码改动版）
- 源码：`/storage/emulated/0/3/限频/dore/src/main.cpp`（原文件已备份 `.bak-20261115`）


---

## 11. 状态延迟与启动冲突修复（2026-11-15 晚）

### 11.1 延迟从哪来

| 环节 | 旧值 | 新值 |
|---|---|---|
| fgd 写 app_fg | 900 ms | **500 ms** |
| powerd 主循环采样 | 2000 ms（`AUX_SAMPLE_MS` 默认） | **500 ms**（新增可配项） |
| 场景驻留 `SCENE_MIN_DWELL_SEC` | 10 / 3 / 1 s | **0**（可配 0–600） |
| App 状态轮询 | 2000 ms | **1000 ms** |
| 结果 | 切应用后 3–8 s 才更新状态 | **约 1–2 s** |

- `AUX_SAMPLE_MS` 加入 `api.sh` 的 `CONF_KEYS` / 默认值 / 校验（100–5000），`conf_set` 后 SIGHUP 立即生效。
- `powerd` 的 SIGHUP 分支补上 `ap.sample_ms` 重载；否则改采样周期必须重启。
- `SCENE_MIN_DWELL_SEC` 下限从 1 放宽到 0，App 的本地钳制同步为 0..600。

### 11.2 fgd 导致 powerd 起不来（关键 bug）

`DaemonManager::find_core_pids()` 原来用 `argv0.find("powerd")` 判断同名进程。
模块目录名是 **`powerd_freqcap`**，所以同目录下的 `fgd` 的 argv0 也包含 "powerd"，
被误认成 powerd 残留实例 → `already_running()` 永远为真，
表现为：**fgd 一启动，powerd 就再也重启不了（写 "daemon already running" 但 pidof 为空）**。

修复：只按**可执行文件名**匹配（`basename(argv0) == "powerd"`），不再按路径子串。
`src/daemon.cpp` 已改并写回 `/storage/emulated/0/3/限频/dore/src/daemon.cpp`。

### 11.3 实测

- 打开 B 站 → 2 秒内 `app_fg=tv.danmaku.bili`，`status.scene=media`。
- 切到微信 → 2 秒内 `app_fg=com.tencent.mm`，`status.scene=social`。
- 设备最终参数：`AUX_SAMPLE_MS=500`、`SCENE_MIN_DWELL_SEC=0`、`INTERVAL=2`。
- 进程：`powerd` 1 个、`fgd` 1 个、`watchdog.sh` 1 个；fgd 每 500 ms 一个短命 `dumpsys`。

### 11.4 最终产物

- App：`2b7d19830ba5ca44009966492f02b01dd63392be4012157584b99f7dd411c60d`
- powerd：`/var/minis/workspace/freqcap/out/powerd-1.3.1-appfg`（`45ac88de…`）
- 源码：`/storage/emulated/0/3/限频/dore/src/{main,daemon}.cpp`


---

## 12. 合并 fgd 与深睡修复（2026-11-15 晚）

- `powerd` 源码新增 `detect_foreground_full()`，一次 dumpsys window 解析焦点/可见性/几何，
  写 `run/app_fg`；`fgd`/`libfgshim`/service.d 全部 `.disabled`，不再有第二个前台进程。
- 修复 `find_core_pids()` 路径子串匹配：模块目录 `powerd_freqcap` 会把 fgd 误判为 powerd。
- `deep_sleep.sh` 替换为 v2 事件驱动版 + `COOLDOWN=120` + AOD 熄屏判定修复。
- 详细验收与证据见 `/storage/emulated/0/3/限频/deep_sleep_fix_report-20261115.md`。
