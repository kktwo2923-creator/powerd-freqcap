# KTU —— 自适配动态限频的极简核心

`ktu` 是自适配动态限频的 `bin/powerd` 替代实现：按场景控制 `scaling_max_freq`，并可选跟随 WALT 原生簇上限。系统或温控改写后让步；不改最低频、调速器或频率节点权限。

## 1.4.1 完整包

以用户提供的 `自适配动态限频v1.4.0.zip` 为底包（内部原 `module.prop` 标为 v1.3.0），替换 `bin/powerd`，另附 `bin/ktufps`，版本统一为 **v1.4.1 / 1401**，模块 ID 仍是 `powerd_freqcap`。原 App 1.0.2、WebUI 前端、启动脚本、游戏名单和独立深睡组件不变；只在 WebUI 后端对齐状态与启停，并停止旧的调速器/风驰参数写入。旧 GPU、AUX、FAS 调度不由 KTU 执行。此包离线交付，不挂接旧 OTA 地址。

```sh
cd ktu
make
make package BASE=/path/to/原始底包.zip OUT=/path/to/freqcap-v1.4.1.zip
make test TEST_ARCHIVE=/path/to/freqcap-v1.4.1.zip
```

完整包保留 App，但底包 App 没有常驻无障碍发布器；已有 FreqCap 发布器时走 `topapp.txt`，否则走系统 cpuset。`ktu/module/` 是另一个仅含核心和配置的独立包目录（ID `ktune`），不等同于以上完整包。

## 兼容性

支持原 App / WebUI 的基础、进阶、关闭及启停契约：基础档不叠加日用场景倍率，进阶档按配置匹配应用场景，两档都会在游戏/黑名单前台释放自身上限；关闭档恢复上限并停止写入。原 UI 中可能仍显示 KTU 不支持的旧功能控件。

```sh
powerd --daemon | --stop | --restart | --status | --probe | --device | --once
       --config PATH | --set KEY=VALUE | --dry-run | --log-level
```

`--probe` 验证 PID 与启动时间、同模块程序路径后打印当前 PID；停止和重启等待旧守护退出，不强杀仍在恢复的进程。

状态输出同样对齐：

| 文件 | 格式 |
|---|---|
| `<模块>/state` | `running` / `stopped` |
| `<模块>/powerd.lock/pid` | `<pid> <starttime>` |
| `<模块>/run/app_fg` | `<epoch> <pkg> <sleeping>` |
| `<模块>/run/fg` | `<pkg>\t<src>\t<game\|normal>` |
| `<模块>/run/status` | `state= / fg= / scene= / game_pkg= / screen= / soc= / limit_mode= / engine= / gpu_result=` |
| `<模块>/run/device` | `model= / market= / device= / soc= / platform= / android= / source=` |
| `<模块>/powerd.log` | `[YYYY-MM-DD HH:MM:SS] 消息` |

## 机型识别

启动时读取 `getprop`；不可用时回退到 `/system`、`/vendor`、`/odm`、`/my_product` 等分区的 `build.prop`，识别型号、市场名、SoC、平台与 Android 版本，并写入 `<模块>/run/device`。日志同时输出识别结果与适配结论：

```text
[2026-12-03 23:23:40] 设备识别 model=PLK110 market=一加 15 device=OP60FFL1 brand=OnePlus soc=SM8850 soc_vendor=QTI platform=canoe board=canoe android=17 sdk=37 build=PLK110_17.0.1.201(CN01) source=getprop
[2026-12-03 23:23:40] 适配结论 一加 15：WALT cap 可用，按 CPU 拓扑动态映射 cluster（policies=2 governor_walt=yes）
```

不启动守护也可单独识别：

```sh
powerd --device          # 输出 KEY=VALUE
```

识别不写死机型：WALT cap 的 cluster 顺序由 `cpu_capacity` / `topology/cluster_id` 动态推导，没有 WALT 节点的设备自动退化为纯 `scaling_max_freq` 限频。

| 机型 | SoC | 平台 | 识别 | WALT cap |
|---|---|---|---|---|
| 一加 15 / PLK110 | SM8850 | canoe | 真机实测 | 可用，2 簇，已实测 |
| 一加 13 / PJZ110 | SM8750 | sun | 夹具验证 | 预期可用（同 WALT 接口，未实测） |
| OPPO Find X8 / PJD110 | MT6991 | mt6991 | 夹具验证 | 预期无节点，仅 scaling_max_freq |
| Xiaomi 15 / 24129PN74C | SM8750 | sun | 夹具验证 | 预期无节点，仅 scaling_max_freq |
| Galaxy S25 / SM-S9310 | SM8750 | sun | 夹具验证 | 预期无节点，仅 scaling_max_freq |

`KTU_GETPROP_DUMP=<file>` 可让 `--device` 解析离线的 getprop 转储，便于在别的机型上先确认识别结果。

## 前台检测与应用策略

前台来源只使用 FreqCap 自带无障碍组件与系统兜底：

1. FreqCap 无障碍推送：`/sdcard/Android/FreqCap/topapp.txt` 及共享存储别名。
2. top-app cpuset：先读 `cgroup.procs`，节点缺失/空时才读 `tasks`；只有唯一合法应用包名才采纳，多候选或截断均判未知。

推送新鲜度 15 秒，包名按 Android 包名规则校验，并剥离 `:remote` 子进程名。桌面、输入法及模块黑名单应用被识别为明确黑名单，不继承上一个应用的场景。

应用策略场景优先级为「游戏 → 视频 → 音乐 → 社交 → 阅读 → 导航 → 相机 → 交互」。场景只读取本模块 `powerd.conf` 的名单与 `games.txt`，不读取其他模块或应用的配置文件。

## 场景策略

读取原版全部场景字段：

```ini
SCENE_ENABLED=1
SCENE_INTERACTIVE_PCT=75    # 普通应用
SCENE_MEDIA_PCT=60          # 视频
SCENE_MUSIC_PCT=40          # 音乐
SCENE_SOCIAL_PCT=55         # 社交
SCENE_READING_PCT=45        # 阅读
SCENE_NAV_PCT=65            # 导航
SCENE_CAMERA_PCT=80         # 相机
SCENE_STATIC_PCT=100        # 息屏

SCENE_MEDIA_PKGS=...
SCENE_MUSIC_PKGS=...
SCENE_SOCIAL_PKGS=...
SCENE_READING_PKGS=...
SCENE_NAV_PKGS=...
SCENE_CAMERA_PKGS=...
```

匹配顺序：`game → media → music → social → reading → navigation → camera → interactive`。
黑名单前台与游戏前台都将 KTU 的 max ceiling 交还系统。

普通日用上限 = `CPU_PCT_*`（按硬件最大频率排序的簇）× `SCENE_*_PCT`，并 **向下吸附到 `scaling_available_frequencies` 档位**。
（不吸附会被内核向上取整，看起来像「没生效」。）

## WALT 原生 cap

KTU 使用高通/一加 WALT 的原生 cluster 上限节点：

```text
/proc/sys/walt/sched_high_perf_cluster_freq_cap
```

该节点是按 WALT cluster ID 排列的整数组（本机 SM8850 为 2 个元素），不是 `policyN/walt/` 调速器参数。KTU 根据 `cpu_capacity` 和 `topology/cluster_id` 将 cpufreq policy 映射到 WALT cluster，再把 KTU 实际持有的 `scaling_max_freq` ceiling 转成对应 cap。只在 KTU 确实持有 CPU max、当前场景不是游戏/黑名单、且 governor 为 `walt` 时写入；外部修改 cap 后立即让步。退出时只恢复仍等于 KTU 所写值的元素。

配置：

```ini
WALT_CAP_ENABLED=1
```

WALT cap 写入使用完整向量、原子账本和 boot_id 校验；写入失败或数组长度/拓扑无法确认时跳过，不猜 cluster 顺序。


## 跨 ROM 帧提交探针（ktufps）

`ktufps` 以 PID 为目标，从其 `/proc/<pid>/maps` 查找进程实际加载的系统 `libgui.so`，校验设备号和 inode，再从 ELF 的可执行文件段解析已知 `Surface` 单次提交入口的偏移。没有可靠入口时返回不可用，不猜偏移，也不使用机型白名单。

```sh
ktufps --symbols                         # 检查本机默认 libgui
ktufps --symbols --lib /path/libgui.so    # 只读分析 ROM ELF，无需 root
ktufps "$PID" 5                         # 默认 tracefs，采集 5 秒
ktufps "$PID" 5 --ebpf                  # 仅用 eBPF
ktufps "$PID" --auto --out "$MODDIR/run/fps"  # 持续采集并发布状态；启动时优先 eBPF
```

- **tracefs**：独立实例里的 `set_event_pid` 只包含本进程线程，读取时再次核对归属；权限不足或无法设置过滤时不采集，不退化成全系统统计。正常退出仅清理本次会话的事件和实例。
- **eBPF**：每个目标和入口只注册一个 perf uprobe，由程序过滤 TGID，按 ringbuf 记录协议消费；不依赖 BTF 或 libbpf。需要内核允许 BPF、ringbuf 和 perf uprobe（以及相应权限）。
- **覆盖**：目前是 arm64；需目标加载兼容的系统 `libgui.so` 和内核允许相应探针。`--auto` 在 eBPF 启动失败或首次有效采样前持续空窗时尝试 tracefs。两个后端均已在一加 15 / Android 17 验证；其他 ROM 未逐台验证。

每秒选择有效样本最多的单个线程计算提交间隔，不混合线程。`fps` 表示**缓冲区提交频率估计，不是实际显示帧率**；同一线程提交多个 Surface 时也不等同于单个 Surface 的帧率。`p95_us` 是 1ms 直方图桶的上界。

### App / WebUI 采样状态

`--out` 通过原子替换写 `KEY=VALUE`；同一路径只允许一个写入者。只有 `state=ok`、`pid` 匹配且 `updated_boottime_ms` 距 Android `SystemClock.elapsedRealtime()` 不超过 3 秒的记录可消费。其它状态（`starting`、`warming_up`、`no_data`、`exited`、`stopped`、`unavailable`）的 `fps`、`avg_us` 和 `p95_us` 为空，不应显示为 0 FPS。即使采样器被强制结束，过期读数也不可复用。

```text
version=1
state=ok
metric=buffer_submit
backend=ebpf
pid=1071
tid=1237
updated_boottime_ms=80630353
events=30
samples=30
fps=30.3
avg_us=33021
p95_us=34000
```

`ktufps` 是独立诊断工具，不随守护自动运行，不接管限频；本次只提供状态协议，App 尚未接入。

## 构建

```sh
make            # 产出 powerd + ktufps，静态 aarch64
make test       # 不需 root，验证 ELF、目标隔离、ringbuf、统计和状态发布
```

`powerd` 不依赖 eBPF；`ktufps` 的 eBPF 后端直接调用内核接口，构建不依赖 libbpf。

## 部署

完整模块优先使用上面的打包目标。若只替换已有 KTU 的核心，先使用该模块自己的 `bin/powerd --stop --config powerd.conf` 等待释放，再原子替换二进制，勿按全局进程名停止其他模块。

## 前台数据源

KTU 只读取 FreqCap 自带无障碍组件写入的 `FreqCap/topapp.txt`、本模块 `games.txt` 与系统 cpuset；不读取其他模块或应用的文件。
