<div align="center">

# 动态智能限频

模块与 App **1.5.0（1500）** · 保留原模块 ID `powerd_freqcap` 和包名 `com.ktwo.freqcap`，可覆盖升级。

**按场景给 CPU / GPU 设上限的 Android 限频模块**：平时压低上限省电降温，游戏与重载自动交还系统，退出后按宽限复位。

[![License](https://img.shields.io/badge/license-GPL--3.0-blue.svg)](LICENSE)
[![Android](https://img.shields.io/badge/Android-11%2B-3DDC84.svg)](#支持环境)
[![Root](https://img.shields.io/badge/KernelSU%20%7C%20Magisk%20%7C%20APatch-supported-black.svg)](#支持环境)
[![Arch](https://img.shields.io/badge/arch-arm64--v8a-informational.svg)](#支持环境)
[![Core](https://img.shields.io/badge/core-C%20%C2%B7%20static%20aarch64-orange.svg)](ktu)

简体中文 · [English](README.en.md)

</div>

---

## 简介

FreqCap 是一款运行在 Root 环境（KernelSU / Magisk / APatch）下的 Android 频率管理模块。它不做"超频""锁频""改调速器"这类侵入式操作，只做一件事：**为每个 CPU 簇和 GPU 写一个上限**，并保证这些上限随时可逆。

- 常态按百分比把 CPU 各簇（超大核 / 大核 / 中核 / 小核）与 GPU 封顶，降低待机与轻载功耗、控制发热；
- 检测到游戏或重载应用时，**只收回模块自己写过的上限**，把调频权交还系统；
- 支持按前台应用类型（视频 / 音乐 / 社交 / 阅读 / 导航 / 相机 / 息屏）应用不同倍率；
- 支持单应用策略覆盖、智能自适应模式、WALT 原生簇上限、GPU 档位上限。

核心用 C 写成，静态链接 aarch64，无第三方运行时依赖；配套 Kotlin / Jetpack Compose App 负责配置与状态展示。

## 特性

- **只做上限，可撤销**：只写 `scaling_max_freq`（GPU 只写 `max_pwrlevel` 或 devfreq `max_freq`）。不改最低频、不改调速器参数、不接管频率节点权限；所有写入前先记录账本，关闭 / 退出 / 游戏交还时只恢复自己写过的值。系统或温控给出更严格的限制时立即让步。
- **三档运行模式**：`限频`（场景倍率，`LIMIT_MODE=scene`）、`智能`（六态 FSM + 负载 / 温度 / 时段学习，`smart`）、`关闭`（`off`，恢复并停止守护）。
- **场景限频**：视频、音乐、社交、阅读、导航、相机、息屏七类，默认名单内置，可自定义；普通应用与未知前台直接使用配置上限，不额外乘系数。
- **单应用策略与黑名单**：在「应用」页为已安装应用指定策略。选择「黑名单 · 系统接管」时，只撤销 FreqCap 自己写过的 CPU、GPU 和 WALT 上限，离开该应用自动重新应用策略；保存写入 `app_policies.tsv`，热加载。
- **前台检测三层，零 fork**：FreqCap 无障碍私有推送（`topapp.txt`，带新鲜度校验）→ `/dev/cpuset/top-app` 直读 → 上次有效前台兜底。默认**不执行 `dumpsys`**（游戏全屏时 WindowManager binder 可能进 D 态并阻塞主循环）。
- **WALT 原生 cluster cap**：按 `cpu_capacity` / `topology/cluster_id` 把 cpufreq policy 映射到 WALT cluster，整组向量原子写入 `/proc/sys/walt/sched_high_perf_cluster_freq_cap`，外部改动即让步。
- **GPU 上限**：KGSL 只写 `max_pwrlevel`（避开 `max_gpuclk` 的热限制 QoS 路径），标准 devfreq 只写 `max_freq`；GPU 上限独立于 CPU 场景倍率。
- **频率吸附**：所有目标都按 `scaling_available_frequencies` **向下吸附**到真实频点，避免内核向上取整造成"看起来没生效"。
- **原生 App**：首次打开初始化（申请 Root、可选启用无障碍）、四格首页、应用策略管理、模块与应用 OTA（哈希校验 + 签名校验）。
- **ktufps 帧提交探针**：从目标进程实际加载的 `libgui.so` 解析符号，tracefs / eBPF 双后端，输出缓冲区提交频率估计。独立诊断工具，不随守护启动。

## 工作原理

```text
             ┌──────────────────── powerd（常驻守护，C） ────────────────────┐
  前台来源    │  每 INTERVAL 秒采样一轮：                                    │
  ──────────▶ │   ① 前台：无障碍推送 / cpuset / last_good                     │
  采样        │   ② 负载与温度：schedstat、thermal、GPU 频点                   │
             │   ③ 决策：配置上限 × 场景倍率 → 与智能包络取更严格者          │
             │   ④ 吸附：向下对齐 scaling_available_frequencies              │
             │   ⑤ 写入：scaling_max_freq / KGSL / devfreq / WALT cap        │
             │   ⑥ 回读：确认生效，记录账本；外部改动或更严限制即让步        │
             └───────────────────────────────┬──────────────────────────────┘
                                             │ 原子状态文件
                                             ▼
             <模块>/run/status、run/device、state、powerd.log
                                             ▲
                                             │ app/api.sh（原生 API）
                                   ┌─────────┴──────────┐
                                   │  FreqCap App（Kotlin）│
                                   └────────────────────┘
```

所有写入都遵循同一条规则：**先记账，再写节点，写后回读；退出时只撤销仍等于自己写入值的项。** 因此模块与系统、厂商调度器、温控服务可以共存，不会互相"抢频"。

## 目录结构

| 路径 | 说明 |
|---|---|
| `ktu/` | **当前主线原生核心**（C，静态 aarch64）。`src/` 守护与策略、`app_api/` 模块内原生 API、`tools/` 帧探针、`tests/` 原生与集成测试、`module/` 仅含核心的独立模块骨架 |
| `freqcap/` | **Android App**（Kotlin / Compose）。`app/src/main/java/com/ktwo/freqcap/` UI、数据层与 root shell 通道 |
| `dore/` | 早期 C++ 调度核心 `powerd`（v1.3.x 时代的完整实现，CMake 构建，含 profiles 与单测），保留作算法与规格参考 |

## 支持环境

| 项目 | 要求 |
|---|---|
| 系统 | Android 11 及以上（App `minSdk 30`；核心在 Android 14 / 17 实测） |
| Root | KernelSU、Magisk、APatch（需可写 `/data/adb/modules`） |
| 架构 | arm64-v8a |
| SoC | 骁龙 8 系（KGSL + WALT 上限可用）；天玑等仅用 `scaling_max_freq`，GPU 视节点而定 |
| 构建（核心） | `gcc`（musl 或 glibc 均可，静态链接）、`make`、`python3`（跑测试与打包） |
| 构建（App） | JDK 17、Android SDK 36、Gradle（工程自带 wrapper） |

## 快速开始

1. 获取模块 ZIP（[Releases](https://github.com/kktwo2923-creator/powerd-freqcap/releases) 发布的 `powerd_freqcap` 包，或按[构建](#构建)自行打包），在 KernelSU / Magisk / APatch 中刷入并重启。
2. 打开 **动态智能限频** App（模块自带，或单独安装同签名 APK）。
3. 首次启动会进入初始化：申请 Root 权限；可选在系统设置中启用无障碍服务（前台检测更准确，跳过也可用 cpuset 兜底）。
4. 在首页选择运行模式（限频 / 智能 / 关闭）与各簇、GPU 上限百分比，改动即时生效。

## 构建

### 原生核心（`powerd` + `ktufps`）

```sh
cd ktu
make            # 产出静态 aarch64 的 powerd 与 ktufps
make test       # 不需要 root：ELF 校验、目标隔离、ringbuf、统计与状态发布
```

`powerd` 不依赖 eBPF；`ktufps` 的 eBPF 后端直接调用内核接口，构建不需要 libbpf。
`make CC=<交叉编译器>` 可交叉编译；默认按宿主 `gcc` 静态链接。

### 模块包

模块包由一个**底包**（历史发布模块，提供 `customize.sh` / `service.sh` / 图标与标签工具等外壳）加上本仓库的 `powerd`、原生 API 与配置生成：

```sh
cd ktu
make package \
  BASE=/path/to/原始底包.zip \
  OUT=/path/to/freqcap-module.zip \
  APP_APK=/path/to/已签名的FreqCap.apk   # 留空则生成不内嵌 APK 的包
```

**1413 本地预览：** [分簇能耗模型](ktu/ENERGY.md) 按实际节点兼容现代、6.1 和 5.x EM 布局。默认 `SMART_EM=off`、`SMART_PASSIVE=0`，不自动启用；`app/api.sh energy_plan` 是只读预览，不是实时功耗。被动整机观察不参与控制。App 1.1.6 / 131 新增「配置 → 能效中心」，支持按簇浏览原生曲线、关闭/观察/应用和被动整机对照，首页显示实时候选与选中簇数。1412 支持基本预览和三态策略；1413 支持被动对照。旧模块不发送不支持的能效命令。

`package.py` 只接受 SHA-256 固定的原始底包（`475379eb…ef6`）、原生版 1408（`3f50a902…fdd`）或 1411（`a9e8542a…0cd0`）。打包时仅提取运行依赖、裁剪发布版 `powerd` 的调试符号，并校验内嵌 APK 的包名、版本与签名证书。

只想装核心、不需要完整模块外壳时，`ktu/module/` 是一个独立的极简模块骨架（模块 ID `ktune`，含 `powerd.conf` 与启动脚本）：把 `make` 产出的 `powerd`（需要帧探针时再加 `ktufps`）复制到 `ktu/module/bin/`，整个目录就是一个可刷入的模块。

仓库只保留源码：发布用二进制、历史模块包与上游第三方归档均不入库（见 [.gitignore](.gitignore) 与 [NOTICE.md](NOTICE.md)）。

### Android App

```sh
cd freqcap
export FREQCAP_KEYSTORE=/path/to/your.jks
export FREQCAP_STORE_PASSWORD=*** FREQCAP_KEY_PASSWORD=*** FREQCAP_KEY_ALIAS=***
./gradlew :app:assembleRelease
```

未提供签名变量时只产出未签名 / debug 包；仓库不包含发布密钥。`-PnoMinify` 可在低内存环境跳过 R8（仅用于本地调试）。

### 早期 C++ 核心（`dore`）

```sh
cd dore
cmake -S . -B build && cmake --build build
ctest --test-dir build --output-on-failure
```

交叉编译到 Android 见 `dore/README.md`（NDK 工具链文件已提供）。

## 配置

配置位于模块目录下的 `powerd.conf`（INI 风格，`/data/adb/modules/powerd_freqcap/powerd.conf`）。常用项：

| 键 | 默认 | 说明 |
|---|---|---|
| `LIMIT_MODE` | `scene` | `scene` 场景限频 / `smart` 智能 / `off` 关闭 |
| `INTERVAL` | `3` | 采样周期（秒） |
| `CPU_PCT_BIG` / `CPU_PCT_MID2` / `CPU_PCT_MID` / `CPU_PCT_LITTLE` | `44 / 50 / 48 / 60` | 各簇上限百分比（相对该簇最高可用频点） |
| `SCENE_ENABLED` | `1` | 是否启用场景倍率 |
| `SCENE_MEDIA_PCT` / `SCENE_MUSIC_PCT` / `SCENE_SOCIAL_PCT` / `SCENE_READING_PCT` / `SCENE_NAV_PCT` / `SCENE_CAMERA_PCT` / `SCENE_STATIC_PCT` | `35 / 40 / 55 / 35 / 65 / 100 / 30` | 各场景倍率（息屏单独生效） |
| `WALT_CAP_ENABLED` | `1` | 仅在模块持有 CPU 上限时收紧 WALT 簇上限 |
| `GPU_CAP_ENABLED` / `GPU_PCT` | 关闭 / `38` | GPU 上限与百分比；不乘 CPU 场景倍率 |
| `GAME_TAKEOVER` | `auto` | 游戏交还策略 |
| `FG_BACKEND` | `auto` | `auto` / `cpuset` 不跑 dumpsys；`dumpsys` 为特殊 ROM 逃生门 |

完整键位与语义见 [`ktu/README.md`](ktu/README.md)。

## 命令行与状态

```sh
powerd --daemon | --stop | --restart | --status | --probe | --device | --clusters
powerd --capabilities | --once | --config PATH | --set KEY=VALUE | --dry-run | --log-level LEVEL
```

`--probe`、`--device`、`--clusters`、`--capabilities` 均为只读，不启动守护、不写频率。

| 文件 | 内容 |
|---|---|
| `<模块>/state` | `running` / `stopped` |
| `<模块>/powerd.lock/pid` | `<pid> <starttime>` |
| `<模块>/run/status` | 原子采样：`status_schema=2`、写入者 PID / start / boot ID、各 `cpu_policyN`（当前 / 节点上限 / 策略目标 / 状态）、前台、WALT、GPU |
| `<模块>/run/device` | `model= / market= / device= / soc= / platform= / android= / source=` |
| `<模块>/powerd.log` | 带时间戳的运行日志 |

App 侧通过模块内 `app/api.sh`（`status` / `conf` / `apps` 等子命令）读取同一份数据；只有 PID、进程启动时间与 boot ID 全部匹配的样本才会被视为实时数据。

## 测试

```sh
cd ktu && make test                                  # 原生 C 单测 + 守护集成测试
cd ktu && make test TEST_ARCHIVE=/path/module.zip    # 额外校验模块包内 API、清单与状态协议
cd freqcap && ./gradlew test                         # App 单元测试
cd dore && ctest --test-dir build                    # C++ 核心单测
```

原生测试不需要 root，也不会写入真实频率节点：GPU、WALT 与频率表通过包装函数和夹具目录注入。

## 兼容性

| 机型 | SoC | 平台 | 状态 | WALT cap |
|---|---|---|---|---|
| 一加 15 / PLK110 | SM8850 | canoe | 真机实测 | 可用（2 簇） |
| 一加 13 / PJZ110 | SM8750 | sun | 夹具验证 | 预期可用（未实测） |
| OPPO Find X8 / PJD110 | MT6991 | mt6991 | 夹具验证 | 无节点，仅 `scaling_max_freq` |
| Xiaomi 15 / 24129PN74C | SM8750 | sun | 夹具验证 | 无节点，仅 `scaling_max_freq` |
| Galaxy S25 / SM-S9310 | SM8750 | sun | 夹具验证 | 无节点，仅 `scaling_max_freq` |

机型不做白名单：启动时读 `getprop`（不可用时回退各分区 `build.prop`）识别型号与平台，WALT cluster 顺序由拓扑动态推导；节点不存在时自动降级，界面不显示对应项。`KTU_GETPROP_DUMP=<file>` 可离线解析 getprop 转储，便于在别的机型上先验识别结果。

## 已知限制

- `ktufps` 目前仅支持 arm64，且要求目标进程加载可解析符号的系统 `libgui.so`；结果是**缓冲区提交频率估计，不是实际显示帧率**。
- 智能模式依赖采样质量：采样不可靠时只维持配置上限，不下调。
- 厂商私有调频框架（如部分游戏的性能模式、厂商"电竞模式"）可能在模块之外另行改频，模块检测到更严限制会让步，但无法阻止其他写者。
- 部分 ROM 的 `top-app` cpuset 含多个候选进程，此时前台会显示"未知"，落到配置上限而不是某个场景倍率。

## 参与贡献

欢迎 Issue 与 PR：请附机型、ROM、Android 版本、模块版本，以及 `<模块>/run/device`、`powerd.log` 相关片段（可脱敏）。涉及频率节点的改动请说明写入路径、回读结果与撤销路径。

## 许可证

本项目以 **GNU General Public License v3.0** 发布，全文见 [LICENSE](LICENSE)。
第三方代码、参考实现与商标归属见 [NOTICE.md](NOTICE.md)。

## 致谢

- [AutoSystemBoost](https://github.com/krilikd-factory/AutoSystemBoost)（MIT）——智能模式六态 FSM、频率包络、时段分桶与会话学习的算法来源；
- Kin / Kin-Daemon —— 前台优先、屏幕切换、负载迟滞与热源判定的实现参考；
- [Soc-Freqcap](https://github.com/Mess1on/Soc-Freqcap) —— 早期模块形态与配置字段的来源；
- 以及所有提交 Issue、帮忙在真机上验证的测试者。
