# FreqCap · 分簇内核能量模型（1413 兼容预览）

1413 在前版现代 EM 读取基础上增加了 Linux 6.1 类无 `performance` 和 5.10/5.15 类 `units=milliWatts` 两种只读 ABI。

**新增功能默认关闭，不替换原有智能状态机。** 这是策略预览，不是续航承诺。取自 LOVE_HP V2.0 的思路仅为“每簇选点、比较边际代价、先预览再选择”，没有引入其脚本、WebUI、系数、频表或 Scene 模板。

## 1415 新增：观察后自动应用

- `SMART_EM=auto`（配套 App 133，需手动选择）：按簇利用原生 EM 和 1414 的兼容频表，各自累计候选；有表但无合适原生建议不降级为兼容算法。使用常规频表，不补 Boost 档。
- 同一可信前台、亮屏、放电、间隔 1–5 秒、数据完整、温度和负载通过原有门槛时才计数。前两次有效采样用于预热；第三次成为首个候选。若此后目标、来源、负载档位和基线不变，第三次相同建议时可自动生效。仅比较原智能上限的下一档，不在已降频结果上继续降频。停止/退出、前台变化、采样断档或约束冲突不沿用历史计数。
- `em_auto_streak` 0–3 是进度最快的簇；`em_auto_applied` 是匹配同一拍 CPU 节点上限且仍由本模块持有的簇数。`stabilizing` 等待重复证据，`unconfirmed` 是已选择但回读未确认，`verified` 代表至少一簇已核实。是否选中与是否生效分开显示。
- `SMART_EM=compat` 是 1414 引入的手动兼容模式，继续只对无表簇保守降一档。原有 `off/observe/apply` 不改变语义，升级不自动启用 `auto`。独立的整机功率对照 `SMART_PASSIVE` 不参与自动降档。

## 早期设置、独立被动观测和只读入口

`SMART_PASSIVE=0` 默认关闭。仅需对没有可靠模型的簇做诊断时，在智能 + `SMART_EM=observe` 下可用 `sh app/api.sh conf_set SMART_PASSIVE 1` 独立开启，关闭改为 `0`。条件、读数含义与适用限制见 [多代兼容](ENERGY-1413-COMPAT.md)。该数据不会改变频率。

- `SMART_EM=off`（缺省或常见非法值）：不作模型选择。已有配置没有这个键也适用。
- `SMART_EM=observe`：只记录能效建议。**原来的智能模式仍正常控制频率**，不能把它当成整套守护只读。
- `SMART_EM=apply`：用户明确设置时，允许符合条件的簇在现有智能上限内额外降一个可用频点。不写最低频、不改调速器、不添加新的写入通道。
- `app/api.sh energy_plan`：独立的只读 JSON 预览，不启动守护、不建锁、不触发压测。可用性取决于当前调用者的权限和挂载视图。**只能在已经确认具有对应功能的新版模块环境使用新接口；不要对旧 powerd 直接传陌生参数，历史版本可能走默认启动路径。** App 1.1.6 / 131 在「配置 → 能效中心」提供原生开关和曲线，无需输入命令。旧 App 130 没有这些控件。

进入页面读取预览；只有切换控制项才会提交单项设置。模型曲线可点按、逐点或按四个参考点浏览，浏览不会修改频率。切换智能模式和允许实际应用各自需要确认。关闭不依赖成功读取能量表。若配置间隔不在 1–5 秒，请先到全局配置修改并保存。1412 可用基础预览，1413 才支持无表簇的被动观测；更老的模块只显示升级提示。

下面是测试人员用法，不是安装指令。在已安装并核实 1413，且已由用户选择智能模式的隔离设备上，进入模块目录后执行。不要同时开启另一套 CPU 调频模块。`SMART_EM=off` 只关闭能效扩展，并不停止原守护。

```sh
cd /data/adb/modules/powerd_freqcap || exit 1
grep -qx 'versionCode=1413' module.prop || exit 1
sh app/api.sh energy_plan
sh app/api.sh conf_get
sh app/api.sh status
```

确认配置、活跃模式、采样时间和有效模型后，如需比较，可选 `sh app/api.sh conf_set SMART_EM observe`。确认下一有效样本的 `em_mode`。允许实际收紧的命令为 `sh app/api.sh conf_set SMART_EM apply`，返回原策略用 `sh app/api.sh conf_set SMART_EM off`，并再次看运行态。`conf_set` 返回 OK 仅说明写入了配置。如原策略也要停，请按原 App 流程选择关闭限频，核查 CPU/GPU/WALT 的归还情况。

`em_ready` 表示当前缓存的有效簇数，`em_candidates` 是模型建议更低的簇数，`em_selected` 是通过当轮目标选择的数量，**不是成功写入数**。`run/status` 中 `em_policyN=候选kHz 选中kHz`，0 表示没有。实际要核对同一份 `cpu_policyN` 的节点上限、目标及 `active/pending/yielded/floor/...` 状态。API 停止或身份未确认时新数值为 -1，调用端仍须按 `sampled_at_boottime_ms` 检验年龄。

## 为什么不锁频跑分

本版只读系统已存在的 `debugfs/energy_model/cpuN`，并核对文件系统类型。不主动挂载，不读取 Scene 私有配置，不根据电流数字猜 mA/µA，不发热压测，不改变系统服务或 SELinux。可用时，模型是内核为每个 CPU 频点提供的容量和功耗估计，**不是整机电流、实测吞吐、FPS 或用户续航**。

`energy_plan` 输出 `measured:false`、`writes:false`。常规频点必须来自该 policy 的 `scaling_available_frequencies`，集合要与核心发现时一致；不吸纳仅在 boost 表中的频点。要求 cpumask 一致；按域识别 `capacity_uw`、`freq_uw` 和 `freq_mw`，按相应公式核对成本、频率、来源及单调性，不跨 ABI 猜单位。完整表上限 128 项。核验细节及无表机型的可选被动观察见 [多代兼容](ENERGY-1413-COMPAT.md)。不选 `inefficient`；最高档被标为低效、有效档少于 4、节点缺失、格式不符或频表超过 64 项均不使用该簇。每个簇独立回退。不承诺兼容使用不同 debugfs ABI 的 ROM。

智能运行期在有可信亮屏、前台和有效智能状态时按需取表；未齐时最多尝试三次、间隔至少 60 秒。成功取齐后使用内存快照，不持续轮询 debugfs。切换 `LIMIT_MODE` 或 `SMART_EM` 会重建缓存。已有缓存不保证跟随内核运行中重建；需要刷新时，先关扩展再重新观察。`energy_plan` 是单独进程的即时读取，不证明后台守护已有相同可见性。

## 参考与实际选择

按每个簇的常规可用最高档分别归一化。四个参考点最大化 `w × (capacity / max_capacity) − (power / max_power)`，权重 0.55 / 1.00 / 1.50 / 2.50，使用 64 位整数比较，同分取低频，允许参考点重合。权重是本版试验参数，不是厂商推荐值。相邻档的分差即加权容量增量与功耗增量的比较。

运行期先完全计算旧智能状态机、场景倍率、学习和热约束下的基线，**不直接下发四档**。仅限智能模式、已确认亮屏与前台、放电、1–5 秒采样间隔且负载、温度数据有效。连续三次同前台同配置的低负载窗口（平均 CPU ≤35%、最忙核 ≤60%、GPU ≤40%，皮温 <40℃、SoC <75℃；两种温度至少一种有效），才允许比较。轻载/中载分别用省电/均衡点作比较下界，性能/极速仅展示。

仅当基线高于该参考点、相邻下一低档合规、效用更高、容量保留至少 92% / 95%、成本下降至少 3% / 4% 才建议。相同输入不会一轮比一轮低。额外限制必须高于当前最低频，且低于经既有限制约束的目标。热态不产生新降档；同窗口连续且信号有效时可延续已持有的候选，信号丢失回到原有热策略。CPU 上限先记账再请求，WALT 只跟随已确认持有的 CPU；无独立 GPU 更改。游戏、黑名单、息屏、信号异常、充电与明显负载增加不产生新建议。

## 回放

采用 `tests/fixtures/PLK110.em`：2026-12-15 一加 15 PLK110，SM8850，6.12.69。仅硬件表，去行尾空格；不内置到运行包。`python3 tests/test_energy.py --json` 在临时目录编译测试版并重建虚拟目录测预览和守护；加 `--plan-only` 只测预览。`make test` 纳入该项。Python ≥3.10，Linux C 编译器，测试需可执行的短路径临时目录。预览包构建与完整测试见 README。内核接口参照 Linux v6.12 的 [energy_model.h](https://github.com/torvalds/linux/blob/v6.12/include/linux/energy_model.h) 与 [energy_model.c](https://github.com/torvalds/linux/blob/v6.12/kernel/power/energy_model.c)。
