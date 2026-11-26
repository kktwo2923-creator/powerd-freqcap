# 自适配动态限频 · 缺陷审查报告

- 日期：2026-11-26
- 审查对象：`/root/dore`（C++17 引擎，v1.3.5fix2 源码，二进制 md5 `e840531223d1e7d6fe3f58947ebf46fb`）
- APP：`/root/freqcap`（Kotlin/Compose）
- 模块：`/storage/emulated/0/3/限频/freqcap-module-v1.3.5fix2.zip`（versionCode 1352）
- 设备：OnePlus / SM8850（2 个 CPU policy：policy0 6 核 3.6288GHz、policy6 2 核 4.608GHz）
- 方法：全量静态审查 + 假 sysfs 端到端复现 + 真机节点/日志抽查
- 基线：`ctest` 22/22 全绿（修复后新增 `fix_regressions`，23/23）；审查期间未修改仓库源码（临时调试已还原，md5 与备份一致）

## 结论

共 16 项缺陷：**4 个 P0、7 个 P1、5 个 P2**。P0-1 在默认配置下就触发；P0-2 在存在真实 fas-rs 且 `FAS_DRY_RUN=0` 时永久触发（出厂 `FAS_DRY_RUN=1` 时是每局一次的 80% 瞬压）；P0-3 在打开 `AUX_DYN_MIN` 后触发；P0-4 在频率表不可读的机型上触发。

| ID | 级别 | 一句话 |
|---|---|---|
| P0-1 | P0 | 游戏“交接”状态只在入场那一帧计算，而那一帧一定是 `kGameEnter` → 系统接管永不生效，模块每轮把 max 顶回硬件最高 |
| P0-2 | P0 | FAS 控制关闭（`FAS_CONTROL_ENABLED=0`）时，状态机仍会进 `kGameFas`，planner 回退到 `FAS_GAME_CAP_PCT=80%`，游戏被永久压在 80% |
| P0-3 | P0 | `AUX_DYN_MIN=1` 时下限只升不降；负载回落后 `min > target max`，`write_max_freq` 直接跳过 → max 永久卡在高频 |
| P0-4 | P0 | `scaling_available_frequencies` 不可读时回退表只有 [max,min]，所有控制器把上限吸附到**最低频**（44%/60% 配置写成 19%/21%） |
| P1-1 | P1 | FAS 的 `floor_index` 可大于 `cap_index`，钳制顺序 `max(cap)→min(floor)` 让 floor 覆盖 cap；节流路径却是相反顺序 |
| P1-2 | P1 | 状态机的风驰入参是环境变量而非真实检测；`POWERD_FENGCHI_GOVERNORS` 完全没被读取 |
| P1-3 | P1 | AUX/FAS 锁的 min 恢复一律写硬件最低，覆盖厂商下限；与「只抬不压」原则冲突 |
| P1-4 | P1 | `TAKEOVER_LOAD_MIN` 被配置白名单拒绝，而出厂 `powerd.conf` 里就写着它 |
| P1-5 | P1 | GPU 原始上限取启动时节点值，崩溃/重启形成棘轮；CPU 已修，GPU 未修 |
| P1-6 | P1 | APP 选「FAS 接管」只写 `GAME_TAKEOVER`，从不写 `FAS_CONTROL_ENABLED`；`FAS_MODE`/`INTERVAL` 是死键 |
| P1-7 | P1 | SIGHUP 不重建 `gsm`/`fas_backend`/`fas_fps`，`GAME_TAKEOVER`、`FAS_DRY_RUN`、`FAS_BIN` 等保存后不生效 |
| P2-1 | P2 | AOD 机型亮屏后最多 20 秒仍被判熄屏（复用旧的 `g_screen_dump_off`） |
| P2-2 | P2 | `AUX_RAMP_*=0` 被解释为 1kHz/ms（1MHz/s），不是“不限速” |
| P2-3 | P2 | GPU 频率表只有一项时，38% 会写成 100% |
| P2-4 | P2 | 账本第一次读取后就 unlink，第二次读取永远失败，`ledger_existed` 恒假、账本每次重写 |
| P2-5 | P2 | 2 簇机型 `[cluster.mid]`/`CPU_PCT_MID*` 与 `PROFILE_SELF_CALIBRATE` 全部失效 |

---

## P0-1 游戏交接状态永不成立：系统接管被模块每轮覆盖

**位置**：`src/main.cpp:2146`（声明）、`src/main.cpp:2221`（唯一赋值）、`src/main.cpp:2464`（`inputs.clear()`）

```cpp
static bool game_handed_over = false;
if (game_active && !prev_game) {          // 只在“入场那一帧”进入
  ...
  game_handed_over = (state == GameState::kGameSystem) || fengchi_now;
} else if (!game_active && prev_game) {   // 只在“退场那一帧”复位
  game_handed_over = false;
}
```

**根因**：`gsm.update()` 在同一次循环里把状态从 `kNormal` 推进到 `kGameEnter`；因此入场那一帧的 `state` **一定是 `kGameEnter`**，不可能是 `kGameSystem`。`game_handed_over` 只有在“入场瞬间检测到风驰”时才为 true；纯系统接管（`GAME_TAKEOVER=system`，或 auto 且无风驰）整局都是 false。

**影响**：
- `game_handed_over` 为 false → `inputs` 不清空 → `planner` 每轮继续跑；`build_plan()` 对 `kGameSystem` 的分支是“接管态：保持在硬件最高频”，于是**每 2 秒把 `scaling_max_freq` 写回硬件最高**。
- 厂商 perfd / 系统热管理 / Scene 压下来的上限，会在一个采样周期内被模块顶回去——这正是“系统接管”要避免的对抗。
- 注释里“kGameSystem = 交给系统调度，停止规划”与实际行为相反。

**复现**（假 sysfs，`GAME_TAKEOVER=system`，进游戏后手动把 policy6 压到 1.5GHz）：

```
system 主动降价 max -> 1500000
1500000 4608000 4608000 4608000 4608000 4608000 4608000 4608000
```

200ms 内被模块恢复成 4.608GHz。日志只有一条“进入游戏态：已解锁”，看不到后续反复写入。

**修复**：
1. 把 `game_handed_over` 改成**每轮重算**，而不是入场赋值：
   ```cpp
   const bool module_fas_owns = fas_active && fas_ctrl.params().enabled;
   const bool handed = game_active &&
       ((state == GameState::kGameSystem) ||
        (state == GameState::kGameFas && !module_fas_owns) ||
        fengchi_now);
   ```
   `fengchi_now` 每轮检测一次（见 P1-2），或在状态变化时检测。
2. `kGameEnter` 仍应解锁到硬件最高，但不置 handover。
3. 退场时正常复位；`kGameExitGrace` 是否算 handover 需要产品确认（当前是继续规划）。

---

## P0-2 FAS 控制关闭时，`kGameFas` 仍按 `FAS_GAME_CAP_PCT=80%` 压制

**位置**：`src/main.cpp:2347`（只有 `fas_ctrl.params().enabled` 才填 `control_map`）、`src/main.cpp:2419`（`pp.game_cap` 回退）、`powerd.conf:39`（`FAS_GAME_CAP_PCT=80`）

```cpp
if (fas_active) {
  if (fas_ctrl.params().enabled) { ... control_map[t.policy] = ...; }
  // 关闭时 control_map 为空
}
...
pp.game_cap = fas_active && ti != control_map.end() && ti->second > 0
                  ? ti->second
                  : pp.hardware_max * cap_pct / 100;   // ← 80%
```

**根因**：`GameStateMachine` 进入 `kGameFas` 只看 `GAME_TAKEOVER`（auto/fas）与 `FasProcessBackend` 是否可启动，**不看 `FAS_CONTROL_ENABLED`**。当控制关闭但外部 fas-rs 可用（或 dry-run 让 `start()` 返回 true）时，状态仍是 `kGameFas`；`control_map` 为空，`pp.game_cap` 回退到 `FAS_GAME_CAP_PCT`（出厂 80），planner 对 `kGameFas` 只使用 `game_cap`。

**影响**：
- 出厂配置 `FAS_CONTROL_ENABLED=0` + `FAS_DRY_RUN=1`：每局游戏先被压到 80% 约一个周期，再切 `kGameSystem`。表现为进游戏瞬间掉一下帧。
- 若用户把 `FAS_DRY_RUN` 改成 0、系统里有 fas-rs：状态一直停在 `kGameFas`，**整局永久 80%**（实测 4 秒后 `2903040 / 3686400`，即 80%）。
- 这与 fix2 的提交说明“刚进游戏还没有 fps 观测时先给硬件最高”直接矛盾：`0` 并没有交给硬件最高，而是交给了 80%。

**复现**（假 sysfs + 假 `fas-rs` 持续写帧，`GAME_TAKEOVER=auto`、`FAS_CONTROL_ENABLED=0`、`FAS_DRY_RUN=0`、`FAS_GAME_CAP_PCT=80`）：

```
after 4s: 2903040 3686400     # policy0=80%、policy6=80%
日志：FAS: 已关闭 · 游戏接管: auto
```

**修复**：
1. `game_cap` 的回退不能用 `FAS_GAME_CAP_PCT`；当 `fas_active && !fas_ctrl.params().enabled` 时应传 `0`（`build_plan` 里 `game>0` 才收紧，0 = 硬件最高）。
2. 更彻底：`FAS_CONTROL_ENABLED=0` 时不要让状态机进 `kGameFas`，或直接把 `kGameFas` 当作 handover（见 P0-1 的 `module_fas_owns`）。
3. APP 的“纯 FAS 接管”必须同时写 `FAS_CONTROL_ENABLED=1`（见 P1-6）。

---

## P0-3 `AUX_DYN_MIN` 下限棘轮：负载回落后 max 永久卡在高频

**位置**：`src/main.cpp:2547-2598`（AUX 动态下限）、`src/planner.cpp:147-157`（`write_max_freq` 遇 `min > target` 直接跳过）、`src/planner.cpp:202-208`（`write_min_if_higher` 只抬不压）

**调用链**：
1. 高负载：AUX 目标 = 日用封顶，`target_min = applied × 60~70%`；`write_min_if_higher()` 把 `scaling_min_freq` 抬到 1.9GHz/2.19GHz。
2. 负载回落：AUX 目标降到 787/883kHz，`target_min` 也跟着降；但 `AUX_MIN_FLOOR_ONLY=1` 时 `cur_min(1.9G) >= want_min` → **不写 min**，下限保持。
3. 同一轮 `write_max_freq(target=787k, cur_min=1.9G)`：内核要求 min ≤ max，代码选择“只设 max、绝不压 min”，于是**直接 return false**。
4. 结果：max 停在 2.112/2.438GHz，min 停在 1.9/2.19GHz；CPU 既不能降频也不能被限频，直到进游戏/退出守护。

**复现**（假 sysfs；`AUX_DYN_MIN=1`、`AUX_MIN_RATIO=90`、`AUX_MIN_FLOOR_ONLY=1`；该复现未设置 `CPU_PCT_*`，用引擎默认 55/60，所以 policy6 上限是 2438400；前 4 秒高负载，后 8 秒低负载）：

```
t=1.0  max0=2112000 min0=1900800 max6=2438400 min6=2194560
...
t=5.0  max0=2112000 min0=1900800 max6=2438400 min6=2194560
after low 8s: policy0 max=2112000 min=1900800; policy6 max=2438400 min=2194560

日志：AUX policy0 档位 4 -> 9 负载 17% 目标频率 787200kHz
      目标上限 787200 低于内核当前下限 1900800（policy0），按「只设 max」策略跳过
```

**影响**：打开 `AUX_DYN_MIN`（源码副本 `/storage/emulated/0/3/限频/dore/powerd.conf` 当前就是 1；出厂模块包里是 0）后，任何一次高负载都会把下限抬上去且永不回落；日用功耗/发热显著变差，且“动态限频”事实上失效。所以这是**条件 P0**，但 WebUI 有开关。

**修复**：
1. 像 `FreqTakeover` 一样记录**自己写过的 min**（`aux_min_policies` 已有值），允许把自己的 min 往下写；只在 `cur_min != own`（厂商/FAS 改过）时保持“只抬不压”。
2. `want_min` 应基于**本轮最终 max**（`final_max`）计算，而不是 AUX 的 `applied`；当 `want_min > final_max` 时，先把 min 压到 `final_max`（如果 cur_min 是我们写的），再写 max。
3. 给 `write_max_freq` 增加一个“允许下调自己写过的 min”的回退路径，避免静默失败。

---

## P0-4 频率表不可读时，所有控制器把上限吸附到最低频

**位置**：`src/sampler.cpp:6-12`（回退表只有 max/min）、`src/planner.cpp:96-102`（`snapped = p.freqs.back()`）、`src/aux_controller.cpp:109-112`、`src/scene_like_controller.cpp:97-99`、`src/scene_limiter.cpp:50`

`read_cpu_policy()` 在 `scaling_available_frequencies` 读不到时，把 `[cpuinfo_max_freq, cpuinfo_min_freq]` 当成频率表。之后的“向下吸附”逻辑是“取第一个 ≤ 目标的频点”；在这张两点表里，任何小于 max 的目标都只能匹配到 **min**。

**复现**（假 sysfs，`scaling_available_frequencies` 置空，其他节点正常）：

```
CPU policy 2 个：policy0(hw=3628800), policy6(hw=4608000)
日封顶 policy0 cap=787200        # 期望 2112000
日封顶 policy6 cap=883200        # 期望 1977600
日用封顶：policy0=787MHz(21%), policy6=883MHz(19%)
dry-run: 写入 policy0/scaling_max_freq=787200
dry-run: 写入 policy6/scaling_max_freq=883200
```

**影响**：任何 `scaling_available_frequencies` 被 SELinux/内核裁剪、只有 `cpuinfo_max/min` 的机型，配置 44%/60% 会被写成 21%/19%（硬件最低频），整机被钉在最低频；AUX/FAS 的 `cap_index` 也会落到 min。这是“多 SoC 自适应”的鲁棒性 P0。

**修复**：
1. 在 `CpuPolicy` 增加 `bool synthetic_freqs`；当表来自 max/min 回退时置 true。
2. 合成频率表时不要只放两个端点：按 min→max 生成 100MHz 阶梯（或至少 16 档），或者所有“吸附”函数在 `synthetic_freqs` 时直接返回 `clamp(target, min, max)`，不写非法频点。
3. `compute_daily_caps` 在 `snapped <= 0` 时不要用 `freqs.back()`，改用 `cap`（让内核 clamp）。

---

## P1-1 FAS 的 floor/cap 钳制顺序不一致，且 `cap_index` 默认 0

**位置**：`src/scene_like_controller.cpp:97-99`（cap_index 搜索，默认 0）、`:225`（节流路径 `max(min(idx,floor),cap)`）、`:309-310`（正常路径 `max(idx,cap)` 再 `min(idx,floor)`）

**问题 A**：`cap_index` 默认为 0。当日用封顶低于该 policy 的最低频点时，搜索不到 `freqs[i] <= top`，`cap_index` 保持 0 = 硬件最高频。FAS 在 `kGameFas` 下不受 planner 的 `daily_cap` 约束，于是会跑到硬件最高。复现：

```cpp
tops = 100000 (3.3%)，freqs = {3000000,2000000,1000000,600000}
cap_index=0 floor=3
target=3000000   // 期望 <=600000
```

**问题 B**：`floor_index` 由 `FAS_FLOOR`（默认 30）计算，`cap_index` 由 `CPU_PCT_*` 计算；当用户把 `CPU_PCT_BIG` 调到低于 `FAS_FLOOR`（例如 20%），`floor_index`（30%）在索引上小于 `cap_index`（20%）。正常路径先 `max(idx,cap)` 再 `min(idx,floor)`，**floor 会覆盖 cap**，FAS 目标跑到 30% 以上，违反“FAS 目标不得超过日用封顶”的既有测试。复现输出：

```
cap_index=12 floor_index=9 current=9 freq=1200000 (cap=600000)
cap violated=1
```

**修复**：
1. `cap_index` 初始化为 `n-1`（最低频），再搜索；或 `std::min(idx, n-1)`。
2. 初始化时强制 `floor_index = std::max(floor_index, cap_index)`（与 AUX 一致）。
3. 统一钳制顺序为 `idx = std::max(std::min(idx, floor), cap)`，节流路径与正常路径共用同一函数。

---

## P1-2 状态机拿到的“风驰”是环境变量，真实检测被绕过；风驰名单配置失效

**位置**：`src/main.cpp:2026`（`gsm.update(..., fengchi_env && ...)`）、`:2188`（入场才调用 `fengchi_active_now`）、`:260-263`（只认 `hmbird`/`scx`）、`src/config.cpp:137`（`POWERD_FENGCHI_GOVERNORS` 默认 `fengchi,fas_rsv,fengchi_v2`）

**问题**：
1. `GameStateMachine::update` 的 `fengchi` 参数来自 `POWERD_FENGCHI_ACTIVE` 环境变量（本来是测试钩子），不是 `fengchi_active_now(policies)`。真机上该 env 永远为空 → `auto` 永远按“没有风驰”走，进入 `kGameFas` 并尝试启动第二个 fas-rs。
2. 入场时的 `fengchi_now` 只用于 `game_handed_over` 与调速器日志，不能阻止 `gsm` 启动 FAS。
3. `POWERD_FENGCHI_GOVERNORS`（含 `fengchi`、`fas_rsv`、`fengchi_v2`）从未被解析；检测硬编码为 `hmbird`/`scx`。使用其他风驰 governor 的 ROM 会被误判为“无风驰”。

**影响**：系统已有 fas-rs/风驰时，模块仍可能启动第二个 FAS 实例；`auto` 的分支与 UI 的“检测到风驰交给系统”不一致；某些 ROM 直接落入 80% 上限（P0-2）。

**修复**：
1. 每轮（或状态变化时）调用 `fengchi_active_now()`，把结果传给 `gsm.update`，并复用于 handover。
2. `fengchi_active_now` 读取 `POWERD_FENGCHI_GOVERNORS` 列表，逐个比较 `scaling_governor`；保留 `hmbird`/`scx` 作为内置项。
3. `FasProcessBackend::start` 在外部已检测到风驰时直接拒绝启动（或返回 true 但不 fork）。

---

## P1-3 AUX/FAS 锁的 min 恢复写“硬件最低”，覆盖厂商下限

**位置**：`src/main.cpp:1321-1330`（`unlock_min_lock` → `restore_min_freq(hw_min)`）、`:1361-1380`（`restore_aux_min` → `aux_hw_min`）、`:2586-2597`（目标高过上限时 `restore_min_freq(hw_min)`）

进游戏、退出 FAS、关键簇切换、`want_min > final_max` 时，都会把 `scaling_min_freq` 写成 `hardware_min`/`freqs.back()`。而 `FreqTakeover` 的做法是保存“接管前原值”，只在自己仍持有该值时还原。AUX 的 journal 也把 `hw` 当成还原值写入 `run/aux_min.saved`。

**影响**：厂商原本把 min 设在 1.2GHz（音频/网络线程保底）的机型，进一次游戏/退出 FAS 后 min 掉到 787MHz，出现卡顿/掉帧；且下次启动读到的“原始值”更低，形成缓慢下降。

**修复**：在每个 policy 第一次写 min 前记录 `original_min`（可落 `run/aux_min_orig.saved`）；恢复时只还原这个原值，并且仅当 `cur_min == 自己写的值` 时动手（与 takeover 的 `ours` 判定一致）。

---

## P1-4 `TAKEOVER_LOAD_MIN` 被配置白名单拒绝，但出厂配置里就有

**位置**：`src/config.cpp:120-123`（`key_allowed` 只放行 `load_defaults()` 里的键 + `GOV_P_`）、`powerd.conf:215`、`src/main.cpp:1319/1914`

`TAKEOVER_LOAD_MIN` 在 `main` 中被读取，但 `ConfigLoader::load_defaults()` 没有登记它；`load_file()` 会打印“忽略白名单外配置键 TAKEOVER_LOAD_MIN”并丢弃。出厂 `powerd.conf` 第 215 行正好写着它。

**影响**：用户无法把 `TAKEOVER_LOAD_MIN` 设为 0（关闭“下限随负载爬”）；每次启动多一条警告日志；WebUI 保存该键也会被静默丢弃（`api.sh` 的 `CONF_KEYS` 允许它）。

**修复**：在 `load_defaults()` 加 `kv_["TAKEOVER_LOAD_MIN"]="1";`，并补一条配置白名单回归测试：遍历所有 `cfg.get_*("KEY")` 的键，断言都能在 `load_file` 后 `has(KEY)`。

---

## P1-5 GPU 原始上限取启动节点值，崩溃/重启形成棘轮

**位置**：`src/main.cpp:1067`（`long gpu_original = gpu.current_max;`）、`:2696`（退出 `gpu_exec.restore(gpu_original)`）

CPU 侧已经用“硬件最高 + 账本”修掉了 ratchet；GPU 侧仍把**启动时读到的当前值**当原始值。若上次是被 SIGKILL/断电打断，节点还停在 422MHz，下次启动把 422 记成原始值，退出/卸载后继续 422，直到重启。

**影响**：反复重启守护后 GPU 上限越来越低；用户看到“卸载了 GPU 还是被限”。

**修复**：与 CPU 一致，默认用 `gpu.hardware_max` 作为原始值（`ORIG_FROM_NODE` 语义可选），或把 GPU 原值写进 `run/gpu_orig.saved`，退出时按账本还原。

---

## P1-6 APP/WebUI 的开关契约断裂：FAS 开关没人写，两个旋钮是死键

1. **APP 选「纯 FAS 接管」只写 `GAME_TAKEOVER=fas`**（`GameSection.kt:87`），从不写 `FAS_CONTROL_ENABLED`。`api.sh:796` 的注释明确说“FAS 默认关，由 APP 开关打开”，但 APP 没有这个开关。结果：用户选了 FAS，`fas_ctrl.params().enabled=0`，控制闭环不运行，只走状态机 + 80% 回退（P0-2）。
2. **`FAS_MODE`**：APP 写入 `powersave/balance/performance/fast`（`GameSection.kt:135`），`config.cpp:164` 只登记默认值，引擎没有任何读取/映射。这个「性能档位」完全无效。
3. **`INTERVAL`**：APP 的「检测间隔」写入（`ConfigScreen.kt:119-130`），C++ 引擎不读；只有 `api.sh` 用它做 WebUI 自己的轮询间隔。用户以为改了主循环周期，实际没有。

**修复**：
- 在 APP 的 takeover 选择里联动写 `FAS_CONTROL_ENABLED`（选 FAS/auto 时=1，选 system 时=0），或在 UI 上明确提示“需在 WebUI 开启 FAS 闭环”。
- `FAS_MODE` 要么映射到 `FAS_TARGET_FPS`/`FAS_FLOOR`/`FAS_MARGIN_BASE` 等参数，要么从 UI 移除。
- `INTERVAL` 改名为“界面刷新间隔”，或让引擎用它作为非游戏采样周期。

---

## P1-7 SIGHUP 不重建 `gsm`/FAS 后端/帧率观测器

**位置**：`src/main.cpp:1186`（`fas_backend` 启动时构造）、`:1187`（`gsm` 构造）、`:1313`（`FasFpsObserver` 构造）、`:1822-1930`（SIGHUP 只更新控制器参数）

`api.sh` 对所有 `GAME_*` / `FAS_*` 键都发 SIGHUP（`api.sh:1056`），但以下键只在启动时读：

- `GAME_TAKEOVER`、`GAME_EXIT_GRACE_SEC`、`FAS_NO_FRAME_TIMEOUT_SEC`（`gsm` 构造参数）
- `FAS_BIN`、`FAS_RUN_DIR`、`FAS_DRY_RUN`（`FasProcessBackend` 构造参数）
- `FAS_RUN_DIR`（`FasFpsObserver` 构造参数）
- `POWERD_CPUBUS_ROOT`、`POWERD_PROC_STAT`、`GAMES_FILE` 等

**影响**：用户在 WebUI/APP 把 `GAME_TAKEOVER` 从 system 改成 fas，保存提示“已保存”，实际整局仍按旧模式；把 `FAS_DRY_RUN` 关掉也不会真的启动外部 fas-rs，直到手动重启守护。

**修复**：
1. SIGHUP 时比较这些键的旧/新值；变化则 `fas_backend.stop()` + 重建 `gsm`（或至少 `gsm.set_takeover()`/`set_grace()`），并 `fas_fps.set_run_dir()`。
2. 对确实需要重建进程的键，在 `api.sh` 保存后调用 `powerd.sh restart`，而不是 SIGHUP；或在 UI 上明确标注“重启生效”。

---

## P2-1 AOD 机型亮屏后最多 20 秒仍被判熄屏

**位置**：`src/main.cpp:206-207`

```cpp
if (now_ms - g_screen_dump_ts < 20000) {
  if (has_bl && !g_screen_dump_off) return false;
  return g_screen_dump_off;      // ← 熄屏后 20s 内一直返回旧值
}
```

AOD 机型熄屏后背光节点仍非 0，`g_screen_dump_off=true`。用户点亮屏幕后，背光非 0 无法区分 AOD/亮屏，代码在 20 秒节流窗口内继续返回 `true`。

**影响**：亮屏后最多 20 秒内 `foreground` 不探测、`SCENE_STATIC_PCT` 仍生效、深度睡眠判断仍按熄屏、游戏态无法进入。表现为“解锁后前几秒很卡/场景不对”。

**修复**：记录上一次背光值，亮屏时 brightness 通常会从小值跳到较大值；检测到明显增大时立即清 `g_screen_dump_off` 并允许一次 dumpsys 探测；或把节流窗口降到 2~3 秒。

---

## P2-2 `AUX_RAMP_*=0` 实际是 1MHz/s

**位置**：`src/aux_controller.cpp:62-63`

```cpp
const long up_limit = std::max(1L, static_cast<long>(params_.ramp_up_mhz) * dt);
```

`0` 通常被理解为“不限速”，这里被 `max(1L, ...)` 变成 1kHz/ms = 1MHz/s；从 1GHz 爬到 2.8GHz 需要 30 分钟。

**修复**：`ramp<=0` 时视为不限速（`std::numeric_limits<long>::max()`），或在配置文档/APP 中明确最小值 1。

---

## P2-3 GPU 单频表时 38% 写成 100%

**位置**：`src/gpu_control.cpp:179-191`

```cpp
for (long f : gpu.freqs) if (f <= target) return f;
return gpu.freqs.back();
```

当 `gpu.freqs` 只有 `[hardware_max]`（`gpu_freq_table` 和 kgsl 表都读不到，只有 `gpu_max_clock`）时，38% 的目标 456MHz 没有任何频点 ≤ 它，函数返回 1.2GHz；日志仍打印“38%”。

**修复**：`freqs.size() < 2` 时不要假装按百分比生效：要么把 `hardware_max * pct / 100` 直接写入节点（让 GPU 驱动自己 clamp），要么标记 `valid=false` 并提示“无频率表，跳过 GPU 限频”。

---

## P2-4 账本二次读取在 unlink 之后，`ledger_existed` 恒假

**位置**：`src/main.cpp:1220-1231`（第一次读取后 `::unlink(ledger_path)`）、`:1234/1260-1265`（第二次读取设置 `ledger_existed`）

第一次读账本后立刻删除；第二次 `std::ifstream lf_in(ledger_path)` 必然失败，所以 `ledger_existed` 永远是 false，`③` 每次启动都重写账本（而不是“只在不存在时写一次”）。`ORIG_FROM_NODE=1` 时，账本里的“真原始值”也永远不会覆盖 `originals`。

**修复**：把两次读取合并成一次：先读入 `ledger_entries`，设置 `ledger_existed`，再还原、再 unlink；不要读两次。

---

## P2-5 2 簇机型：`[cluster.mid]`、`CPU_PCT_MID*`、`PROFILE_SELF_CALIBRATE` 失效

- `compute_daily_caps`：`n=2` 时 tier0 用 `pct_little`、tier1 用 `pct_big`，`CPU_PCT_MID`/`MID2` 永不参与（SM8850 就是 2 个 policy）。
- `band_for`：`idx>0 && idx<total-1` 才返回 `band_mid`；`n=2` 没有中间索引，`SM8850.toml` 的 `[cluster.mid] soft_limit_pct=72` 永远不会应用到 policy0（6 核簇）。
- `PROFILE_SELF_CALIBRATE`：`pinned` 判据用 `hw_max * soft_pct/100`（默认 72%），而实际生效的上限是 `min(daily_cap, soft_cap)`；默认 `CPU_PCT_MID2/LITTLE` ≤60%，频率永远达不到 72% 的 97%，所以永远不触发学习/调整。

**影响**：2 簇机型上“中核/次大核”旋钮、SoC 的 mid 甜点、自动甜点学习全部是死代码；6 核簇实际由 `CPU_PCT_LITTLE` 控制，命名与直觉不符。

**修复**：角色按 `hardware_max` 排名 + 核数判定（2 簇时把非 prime 视为 mid）；`BandCalibrator::observe` 的 `ceil_freq` 用**实际生效上限**而不是 `soft_pct`。

---

## 附：其他已确认的正常项（避免重复排查）

- `ctest` 22/22 全绿；`e2e_restore` / `crash_recovery` / `fas_e2e` / `aux_min_e2e` 均通过。
- `planner` 的 `min ≤ max` 地板逻辑、`daily/aux/scene` 取最小链在正常运行下正确。
- `FreqTakeover` 的 `ours` 判定、dwell/step、vendor-min 保护逻辑正确。
- `screen_is_off_now` 的背光=0 快路径、充电检测、深度睡眠的启动/停止条件在真机上可用。
- `FAS` 帧时间闭环的控制量单位、margin 缩放、util 门限、簇间 ±100MHz 约束与 `test_fas_law` 一致。

## 建议修复顺序

1. **P0-1 + P0-2 + P1-2**（同一块状态机/交接逻辑，一次改完）
2. **P0-3**（AUX min/max 联动，补 e2e）
3. **P0-4 + P1-1**（频率表回退与 cap/floor 钳制，补单测）
4. **P1-3/P1-4/P1-5**（min 原值、白名单、GPU 账本）
5. **P1-6/P1-7**（UI 契约与热重载）
6. **P2**（体验/边角）

## 验证建议

- 为 P0-1/P0-2 加一个 e2e：`GAME_TAKEOVER=system` 时，游戏态外部写 1.5GHz 后 2 秒内不得被改回；`FAS_CONTROL_ENABLED=0` 时游戏 max 必须=硬件最高。
- 为 P0-3 加一个 e2e：高负载 4 秒 → 低负载 8 秒，断言 `scaling_max_freq` 能回落到日用封顶。
- 为 P0-4 加一个单测：删掉 `scaling_available_frequencies`，断言日用封顶仍是 44%/60% 而非 min。
- 为 P1-1 加一个单测：`FAS_FLOOR=40` + `CPU_PCT_BIG=20`，断言 FAS target ≤ 20%。
