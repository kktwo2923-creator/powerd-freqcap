# NOTICE

本文件说明 **自适配动态限频 / FreqCap**（下称"本项目"）的版权归属、第三方代码来源与授权范围。

## 1. 本项目

Copyright (C) 2024–2026 Ktwo

除另有说明外，本仓库中的源代码、脚本、配置与文档均以 **GNU General Public License v3.0** 授权发布，全文见根目录 [LICENSE](LICENSE)。

按 GPL-3.0 再分发本项目（修改版或原版）时，须：

1. 保留本文件与 `LICENSE`；
2. 向接收者提供对应完整源码（含你作出的修改）；
3. 不以作者名义为你的修改版本背书；
4. 保留所有版权与授权声明。

## 2. 第三方代码与参考实现

| 来源 | 位置 | 许可证 | 说明 |
|---|---|---|---|
| [AutoSystemBoost](https://github.com/krilikd-factory/AutoSystemBoost)（commit `5039871`，作者 Dima Krylov） | `ktu/src/smart_policy.c`、`ktu/src/smart_policy.h`、`ktu/src/smart_sample.c` | MIT | 智能模式六态 FSM、频率包络、时段分桶、置信门控与会话学习。MIT 与 GPL-3.0 兼容；`smart_policy.*` 文件头的 SPDX 标识保留为 MIT。许可证原文见 [`ktu/ABS-LICENSE`](ktu/ABS-LICENSE) |
| Kin / Kin-Daemon | `ktu/` 前台检测、场景与热决策设计；`dore/` 早期实现 | 按其上游仓库声明 | 仅作实现参考（前台优先、屏幕切换、负载迟滞、热源判定、按硬件比例缩放），不复制其守护进程、不读取其配置或运行态文件 |
| [Soc-Freqcap](https://github.com/Mess1on/Soc-Freqcap)（作者 梦笙Mess1on） | 设计参考（未随仓库分发） | 按上游仓库声明 | 早期模块形态、配置字段与场景分类的来源。本仓库**不包含**上游代码或二进制，如需参考请访问其原始仓库 |
| 原 FreqCap 模块外壳（`powerd_freqcap` 历史发布包） | 打包底包（未入库） | 本项目作者所有 | 仅作为 `ktu/package.py` 的打包底包，脚本会校验其 SHA-256 |

> 项目初期为对标做过第三方应用（若晴官调限频 V11.14）的静态分析与参数抄录：**结论与数值影响过部分设计判断**（写后回读与回滚、多个上限取最小值等，先在早期 C++ 引擎中落地，当前原生核心沿用同一约定），但这些文档、派生脚本与其实现细节**均不在当前仓库中分发**，仓库只发布本项目自己的代码。相关文件的本地归档不构成对本仓库的授权扩展。

## 3. 平台与系统接口

- `ktu/tools/` 的 eBPF 后端直接使用 Linux UAPI 结构与 `bpf(2)` 系统调用，不链接 libbpf。eBPF 程序加载时声明的 `license = "GPL"` 是内核允许使用相应 helper 的运行时要求，与本仓库的文件级授权相互独立。
- Android、Kotlin、Jetpack Compose、AndroidX、MiUIX 组件与 Kyant Shapes 等依赖按其各自许可证（Apache-2.0 等）使用，未修改其授权条款。

## 4. 商标

Android 是 Google LLC 的商标；KernelSU、Magisk、APatch、Qualcomm Snapdragon、MediaTek Dimensity 等名称与商标归其各自所有者。本项目与上述主体无隶属或背书关系。

## 5. 免责声明

本软件按"现状"提供，不附带任何明示或默示担保。修改频率上限会影响功耗、发热与性能表现，请在理解风险的前提下自行决定是否使用；因使用本软件造成的设备异常、数据丢失或其他损失，作者不承担责任。详见 GPL-3.0 第 15、16 条。
