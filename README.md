# freqcap-stack · 自适配动态限频 全栈工程

Android 端动态频率调度器的完整工程：C++ 调度核心 + 管理 APP + Magisk/KernelSU 模块打包 + 规格文档 + 参考实现。

- 归档时间：2026-11-24
- 规模：735 文件 / 约 220 MB（含历史模块与发布包）
- 目标平台：Snapdragon 8 系列（kgsl / cpufreq / WALT），Android 14+

## 目录

### `dore/` — 调度核心（C++）

模块内常驻的调度守护进程 `powerd`，约 14,500 行 .cpp/.hpp，含六态智能模式。

```
src/        调度主循环、频率决策、负载采样、游戏态识别
include/    公共头
profiles/   机型/场景配置
tests/      单元测试 + e2e
tools/      辅助工具
powerd.conf 默认配置
```

构建：`./build-static.sh`（glibc 静态兜底，无需 NDK）/ `./build-android.sh`（NDK）

设计要点在 `ref_pack/` 的规格文档里。

### `freqcap/` — 管理 APP（Kotlin）

11,160 行 / 67 个 .kt，Android 前端，通过 root shell 通道读写 `powerd` 状态与配置。

```
app/src/main/java/    UI + su 通道 + 状态解析
docs/                 界面说明
build.sh / deliver.sh 打包与投递脚本
```

> 发布签名密钥不纳入仓库。构建 Release 时通过 `FREQCAP_KEYSTORE`、`FREQCAP_STORE_PASSWORD`、`FREQCAP_KEY_PASSWORD`（或同名 Gradle Property）提供；密钥文件仅保存在本机或 CI Secret 中。

### `modules/` — 模块打包（历史版本 + 当前发布）

每个版本都是可直接刷入的完整 KSU/Magisk 模块工程，含 `customize.sh` / `service.sh` / `post-fs-data.sh` / `module.prop` / `webroot` / `bin/powerd` / `app/freqcap.apk`。

| 目录 | 版本 | 说明 |
|---|---|---|
| `v1.2.7fix/` | 1.2.7 | 早期稳定版 |
| `v1.3.2/` | 1.3.2 | 引入深睡策略 |
| `v1.3.4/` | 1.3.4 | GPU 频率表修复、帧率检测修复 |
| `v1.3.6/` | 1.3.6 | 游戏交接/动态下限/频率表回退等 16 项修复 |
| `v1.3.6fix1/` | 1.3.6fix1 | 历史发布（1361），APP 1.0.10 |
| `v1.2.6/` | 1.2.6 (1370) | 历史发布：参考 AZenith 结构优化 19 项（事件唤醒 / run/cmd / app_state / 宽限 / 预测温控 / games.json / 日志限流 / 状态去抖） |
| `v1.3.6-1371/` | 1.3.6 (1371) | 历史（未发 OTA）：小窗游戏态、GPU Hz 对比与重试、与 Kin 互斥、FAS_RUN_DIR=run/fas、卸载恢复 game_perms |
| `v1.3.6-1372/` | 1.3.6fix2 (1372) | 历史发布：GPU 写放大、默认值、版本串修复 |
| `v1.3.6-1373/` | 1.3.6fix3 (1373) | 历史发布：修复 min 接管热切换、GPU 档位、热重载、配置锁与停止延迟；补全六态智能模式/SoC 预设/学习 |
| `v1.3.8-1375/` | 1.3.8 (1375) | 历史：前台候选集合判定 + cpuset 路径自动探测、app_state 校验、LIMIT_MODE 热切换重启、恢复账本失败保留、升级停深睡并保留账本、卸载补齐 GPU/governor/参数、深睡闹钟 origWhen、看门狗/WebUI 精确识别守护 |
| `v1.3.9-1377/` | **1.3.9 (1377)** | **当前发布**：前台检测改用 Kin 方案，并**自带无障碍组件**（模块内置「限频前台检测」App 写 `/sdcard/Android/FreqCap/topapp.txt`，原子替换 + 10s 心跳 + 息屏不写），守护按 mtime 判新鲜；无推送时按 Kin getTopAppFast 读 cpuset（procs 优先/tasks 兜底/取最后一个合法包），再 last_good_alive 兜底 |

### `ref_pack/` — 规格与改造路线（15 篇 md）

不是代码，是这套系统为什么这么设计的完整推导：校准勘误、对标分析、动态跟随算法规格、阶梯与冷启动、状态与命令协议、稳定性清单、帧率测量、线程亲和。

**改 `dore/` 之前先读这里。**

### `soc_ref/` — 参考实现

其他实现方案的取样（`fc/`、`x/`），用于对标频率档位划分与阈值策略。含完整模块结构与 APK 样本。

### `fgd/` — 帧率守护

独立的帧率采集进程：`fgd.c` 守护 + `fgshim.c` 注入层 + `libfgshim.so` + 模块外壳。

## 相关仓库

- `Hiokh/reverse-archive` — 逆向分析产物（若晴官调 / elite-freq / CpuTurboScheduler 等）
- `Hiokh/minis-lab` — MCP 连通性验证仓

## 构建与刷入

```bash
# 核心（无 NDK，静态链接）
cd dore && ./build-static.sh

# APP
cd freqcap && ./gradlew :app:assembleDebug

# 模块（把新产物塞进模块工程后打包）
cd modules/v1.3.4 && zip -r ../freqcap-module.zip . -x '.git/*'
```

## 说明

- 所有构建产物（`build/`）、本地环境（`local.properties`）已在 `.gitignore` 排除。
- 模块内的 `app/freqcap.apk` 是已签名分发件，保留用于追溯每个版本实际发布的内容。
- 历史记录从本次归档开始，早于此的修改没有版本信息。
