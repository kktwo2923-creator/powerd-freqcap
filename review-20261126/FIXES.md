# 自适配动态限频 · 修复说明（2026-11-26）

基线：v1.3.5fix2 源码（22 项测试）；新增 fix_regressions 后 23 项；修复后版本 **v1.3.6**（module versionCode 1360）。
修复前备份：`/root/dore.bak-20261126`、`/root/freqcap.bak-20261126`。

## 修复清单

| ID | 状态 | 改动 |
|---|---|---|
| P0-1 | 已修 | `game_handed_over` 改为**每轮重算**；`kGameSystem` / 外部 FAS / 风驰时真正停止 planner 写入 |
| P0-2 | 已修 | `kGameFas` 的 `game_cap` 不再回退到 `FAS_GAME_CAP_PCT`；无 fps 时传 0（=硬件最高）；`FAS_GAME_CAP_PCT` 只作为 FAS 目标的额外上限 |
| P0-3 | 已修 | AUX 动态下限允许**下调自己写过的 min**；`want_min` 限制在本轮 `final_max` 以下；先降 min 再写 max |
| P0-4 | 已修 | `scaling_available_frequencies` 不可读时生成 16 档合成阶梯（只有 max 时 8 档），不再只放 `[max,min]` |
| P1-1 | 已修 | FAS `cap_index` 默认最低频；`floor_index` 强制 ≥ `cap_index`；统一 `clamp_index()`（先 floor 后 cap） |
| P1-2 | 已修 | 风驰检测每轮做（进程扫描缓存）；`POWERD_FENGCHI_GOVERNORS` 生效；`gsm.update` 使用真实检测结果而非 env |
| P1-3 | 已修 | AUX/FAS 锁记录并还原**写前原值**；退出/进游戏先恢复 max 再恢复 min |
| P1-4 | 已修 | `TAKEOVER_LOAD_MIN` 加入 `load_defaults()` 白名单 |
| P1-5 | 已修 | GPU 原始上限默认取硬件最高（`ORIG_FROM_NODE=1` 可退回旧语义） |
| P1-6 | 部分 | App 增加 `FAS_CONTROL_ENABLED` 开关，选 FAS 自动开/选系统自动关；移除未实现的 `FAS_MODE` 档位；`INTERVAL` 文案改为“界面刷新间隔”。APK 需云编译 |
| P1-7 | 已修 | SIGHUP 重建 `gsm` 的 takeover/宽限/超时、`FasProcessBackend` 的 bin/run/dry-run、`FasFpsObserver` 的 run_dir |
| P2-1 | 部分 | AOD 已知熄屏且背光非 0 时 dumpsys 节流 20s → 3s；彻底区分 AOD/亮屏需真机验证 |
| P2-2 | 已修 | `AUX_RAMP_*_MHZ=0` 视为不限速（此前是 1MHz/s） |
| P2-3 | 已修 | GPU 频率表少于 2 项时直接写百分比目标，不再返回 100% |
| P2-4 | 已修 | 账本只读一次；不再 unlink，崩溃恢复后保留原始值 |
| P2-5 | 未修 | 2 簇机型的 `[cluster.mid]`/`CPU_PCT_MID*` 语义与 `PROFILE_SELF_CALIBRATE` 仍受限；属设计/调参问题，需单独确认 |
| P2-6 | 已修 | `uninstall.sh` 在守护已死时按 `<conf>.originals` + `run/*.saved` 兜底还原 max/min |

## 关键代码位置

- `src/main.cpp`
  - `fengchi_active_now()` / `gsm.update` / `game_handed_over`
  - AUX min 账本（`aux_min_orig`）、min 写入块、FAS 锁定块、退出恢复顺序
  - 账本读取/保留、GPU 原始上限、AOD 节流
- `src/scene_like_controller.cpp`：`clamp_index()`、`cap_index`/`floor_index` 初始化、四处钳制
- `src/aux_controller.cpp`：`cap_index` 默认值、ramp=0
- `src/sampler.cpp` / `include/sampler.hpp`：合成频率阶梯、`synthetic_freqs`
- `src/gpu_control.cpp`：单频表 GPU 百分比
- `src/config.cpp`：`TAKEOVER_LOAD_MIN`
- `src/game_state.cpp` / `include/game_state.hpp`：状态机热更新 setter、`FasProcessBackend::reconfigure`
- App：`GameSection.kt`、`ConfigScreen.kt`、`app/build.gradle.kts`（113/1.0.10）

## 验证

### 单元/集成
```text
cd /root/dore && cmake --build build -j4
cd build && ctest --output-on-failure
100% tests passed, 0 tests failed out of 23
```

### 假 sysfs 复现（修复后）

1) `GAME_TAKEOVER=system`，进游戏后外部写 policy6=1500000：
```text
1500000 1500000 1500000 1500000 ...   # 不再被顶回 4608000
```

2) `GAME_TAKEOVER=auto` + `FAS_CONTROL_ENABLED=0` + 假 fas-rs + `FAS_GAME_CAP_PCT=80`：
```text
after 4s: 3628800 4608000             # 不再停在 80%（2903040/3686400）
```

3) `AUX_DYN_MIN=1`，高负载 4s → 低负载：
```text
after high: max0=2112000 min0=1900800 max6=2438400 min6=2194560
after low:  max0=787200  min0=787200  max6=883200  min6=883200
after exit: max0=3628800 min0=787200 ...   # max 回硬件，min 回原值
```

4) 清空 `scaling_available_frequencies`：
```text
日用封顶：policy0=2030MHz(55%), policy6=1814MHz(39%)   # 修复前 787/883
```

5) 厂商 min=1.2G/1.4G 的退出恢复：
```text
exit max/min: 3628800/1200000  4608000/1400000
```

### 真机二进制
```text
/data/local/tmp/powerd-fix --config /data/local/tmp/ptest.conf --once --dry-run
→ 识别 2 个 policy、GPU 422MHz (38%)、perf_event_open 就绪、正常退出
```
musl 静态 ELF，无动态段；md5 `c76f9913401b4be4c37e89203f5dfd08`。

## 产物

| 文件 | md5 | 说明 |
|---|---|---|
| `build-android/powerd` | `c76f9913401b4be4c37e89203f5dfd08` | v1.3.6 静态二进制（musl，1,968,656 B） |
| `freqcap-module-v1.3.6.zip` | `c17eae5d0a95711ec63ef3765714a0cb` | 模块包（5,354,724 B） |
| `freqcap` 源码 | versionCode 113 / 1.0.10 | 需云编译 APK |

## 仍需云编译 / 真机确认

1. **APP APK**：本沙盒无 Gradle wrapper jar / Gradle 缓存，`assembleDebug` 无法执行；`GameSection.kt` 的改动需在云编译后安装验证。
2. **模块内置 APK**：v1.3.6 模块包仍是旧 `freqcap.apk`（112/1.0.9）；云编译出 113 后需替换 `modules/v1.3.6/app/freqcap.apk` 并重打包。
3. **AOD 亮屏**：已把 20s 缩到 3s，彻底判定需在 OnePlus/OPPO 真机看 AOD 亮度行为。
4. **2 簇 mid/band**：`[cluster.mid]` 在 2 簇机型不生效、`PROFILE_SELF_CALIBRATE` 默认被 `CPU_PCT` 覆盖，属设计/调参问题，未擅自改语义。
5. **真机安装**：当前设备没有安装 `powerd_freqcap`，policy0/policy6 的 1440000/1497600 是 Scene daemon 压的；安装前请先确认 Scene 与模块的接管关系。

---

## 发布修正：v1.3.6fix1（2026-11-26 13:45）

v1.3.6（1360）先发了模块、内置 APP 仍是 1.0.9；随后在编译服务器
`43.131.227.76`（Debian 13 / JDK17 / Gradle 8.14.3 / Android SDK 36）用
`assembleRelease` 编出 APP 1.0.10（113），重发模块 **v1.3.6fix1（1361）**。

### APP
- 文件：`freqcap-1.0.10-113.apk`
- 大小：6,358,765 B
- md5：`160fafee18f0e89848221260b34a3f7f`
- versionCode 113 / versionName 1.0.10
- 签名：`CN=K2 Analysis, OU=FreqCap, O=Ktwo`，证书 SHA-256
  `0a6a6575d8631f5eca1ad7519636a2f9a222b85e215eacec5092c00dc5806850`（与旧 1.0.9 一致，可覆盖安装）
- 构建：`/opt/gradle-8.14.3/bin/gradle --no-daemon --max-workers=1 :app:assembleRelease`
  （`-PnoMinify` 先验证，最终用 R8 压缩版）

### 模块
- 文件：`freqcap-module-v1.3.6fix1.zip`
- 大小：5,354,732 B
- md5：`2b70c19f57c04b2ad1841184c59ef9ac`
- versionCode 1361 / versionName `v1.3.6fix1`
- 内置 `app/freqcap.apk` 已是 113 / 1.0.10（md5 `160fafee...`）

### OTA（已校验）
- 模块：`project=freqcap` → 1361；`/api/check?project=freqcap&code=1360` → `hasUpdate=true`；
  `/api/module.json?project=freqcap` → v1.3.6fix1。
- APP：`project=freqcap_app` → 113；`/api/check?project=freqcap_app&code=112` → `hasUpdate=true`。
- 模块下载回读 5,354,732 B / md5 一致；APP 下载回读 6,358,765 B / md5 一致。
- `force=false`。
