# 1413 多代 Energy Model 兼容

## 表格式

- **现代 6.6/6.12**：`flags=0x1/0x3`；每个 `ps:` 有 `frequency, performance, power, cost, inefficient`；成本 `power*10/performance`。
- **6.1**：同样是 `flags`、`frequency,power,cost,inefficient`，没有 `performance`；以同域所有 CPU 的一致 `cpu_capacity` 和完整 EM 最高频推导容量，原生成本是 `F*power/f`。
- **5.10/5.15**：域只有精确的 `units=milliWatts`，每个 `ps:` 只有 `frequency,power,cost`；功率转换为 µW，原生 64 位成本 `F*power*1000/f`，由完整表逆序推导 `inefficient`。

flags 和 units 不能混用，bogoWatts、未知单位、人工模型、缺字段、链接、溢出和成本不一致均拒绝当前簇，不影响其他簇。完整 EM 最高频与 cpufreq 的常规最高频分开：前者仅用于旧成本和容量，后者才进四档和限频目标。Boost 状态不自动加入候选。

## 运行语义

`SMART_EM=off` 默认；`observe` 只比较；`apply` 只有满足既有智能模式、稳定亮屏前台、放电、低负载、温度有效等条件才额外降低一个 OPP。读不到可信表按簇沿用旧策略，绝不跨机型套数据。没有经核验的表时，保留原有智能调度。可选 `SMART_PASSIVE=1` 做独立对比，绝不把整机功耗换算成每簇功率，不生成或下发任何被动限频目标；不计入 `em_ready`。

## 无表时的被动观察（与 EM 选点隔离）

只有 `LIMIT_MODE=smart`、`SMART_EM=observe` 或 `apply`、`SMART_PASSIVE=1`、存在无有效 EM 的簇且满足负载保护时才收集；表齐则 `model`。观察的是同一前台下自然出现的功耗差异，不会主动制造负载，既有限频仍正常工作。

- 电量计按 Linux 的 `charge_counter` 微安时和 `voltage_now` 微伏计算 `ΔµAh × mean(µV) × 3.6 / Δms`，结果是**电池侧整机平均微瓦估计**。不猜 `current_now` 的 mA/µA。只支持正向递减、存在合理 `charge_full` 并与电池百分比大致相符的计数器；有效电压 2.8–5.2 V。每窗至少 60 秒、至少 12 个增量采样、至少六次电量下降；跳变、充电、计数器反向、采样间隔异常、温升、亮度改变等清空对照。无可信传感器则不报数字。
- 所有簇都读 `stats/time_in_state`，与 `_SC_CLK_TCK` 和实际时长核对。每簇单一常规频点须驻留 ≥90%，总计时与窗口误差 ≤5%，额外 Boost 档有任何增量即作废。
- 只对同一前台且亮度不变、温度/CPU/最忙核/GPU 负载接近、其他簇主驻留频点不变的四个连续窗口做 A/B/B/A 对比；仅一个无表簇可变，A/B 必须相邻，同一档两次读数差异 ≤10%。符合才有 `passive_state=paired`，原始双向结果在 `passive_pair`；差异反向也保留。`passive_system_uw` 为最近一次合格窗口的整机值，非瞬时，未取得为 -1。结果只暂留内存，接口通过原有运行状态文件发布，窗口不会累积进原有学习模型。
- 通信、屏幕内容、后台活动仍然可能影响对照。自然驻留很难满足时允许一直没有匹配，不代表硬件故障。不会把这些数据当成原生 EM、节电比例或自动降频依据。`SMART_PASSIVE=0` 或 `SMART_EM=off` 可停止观察。

## 复现

```sh
make test
CC='gcc -static' python3 -B tests/test_em_compat.py
python3 -B tests/test_energy.py --plan-only
```

夹具覆盖现代、6.1、legacy mW、Boost 高于常规最高、非相邻低效、同成本平局、容量不一致、错误单位、混合 ABI、缺 performance、坏 cost、符号链接、单至四簇。
