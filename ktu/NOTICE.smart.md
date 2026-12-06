# 智能模式算法与来源

本模块 `src/smart_policy.c` 参考并改写以下智能策略实现：

- [AutoSystemBoost](https://github.com/krilikd-factory/AutoSystemBoost), commit `5039871ef2978acb45334a1a8f2747ded6731a40`, `src/asb_fsm.h`, `src/asb_fsm_bounds.generated.h`, `src/asb_smart.h`: 六态 FSM、频率包络、时段分桶、置信门控及会话学习。MIT License, Copyright (c) 2026 Dima Krylov。
- Kin-Daemon `include/AutoFsm.hpp`, `include/AutoMode.hpp`, `include/ThermalDecision.hpp`, `include/ForegroundObservation.hpp`：前台优先、屏幕切换、负载迟滞、热源判定和按硬件比例缩放的实现参考。其智能算法沿用上游 AutoSystemBoost 声明，Kin 仓库其他代码的许可请以对应仓库为准。

本实现不复制 Kin 或 ABS 的驻留守护，不读取它们的配置或运行态文件；只在原 FreqCap 模块的 CPU 上限账本内部计算更低的上限，保持 GPU/WALT/游戏豁免和原有节点所有权规则。经代码适配，与上游不逐字节相同。上游 MIT 许可证原文见此目录下 `ABS-LICENSE`。
