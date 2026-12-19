# KTU —— 动态智能限频的极简核心

`ktu` 是动态智能限频的 `bin/powerd` 替代实现：按场景控制 CPU `scaling_max_freq`，并可选同步 WALT 簇上限、单独设置 GPU 上限。系统或温控的较严限制优先；不改最低频、调速器或频率节点权限。

## 1.5.1 / 1501 前台检测

- 系统绑定服务仍要求 `BIND_ACCESSIBILITY_SERVICE`，用户自愿开启。空窗口列表可查询活动根；焦点窗口根不可读时核对活动窗口 ID，或在无冲突时用同一焦点窗口的新事件，不把另一侧分屏当成前台。每次最多查询两个根，API 33+ 不预取子树。
- `freqcap_accessibility` 是本应用私有提示，`top_app_cpuset` 是系统回退，`freqcap_legacy` 仅表示旧版兼容文件。过滤常驻键盘进程；两个真实应用候选不唯一时不猜测。应用清单仍由包管理器提供，不依赖无障碍。
- 刷入后重启，确认 App 与模块均为 1501。进入设置检查「前台检测辅助」是否已连接，切换两个应用，各停留至少一个检测周期，查看守护记录的包名和来源。已授权并不等于服务已连接。私有提示路径适用于 Android 主用户，其他用户请以系统回退结果为准。

## 1.5.0 / 1500 动态智能限频

模块与 App 共用名称与版本码。完整包使用 `module/module.prop` 的六行模板，功能变化写在更新日志，不覆盖简介。升级版本时需要同步 `src/version.h`、`module/module.prop` 和 `../freqcap/app/build.gradle.kts`，App 保留原签名和 `com.ktwo.freqcap`。

Android 启动后在管理器刷入，若检测到更高版本，可按音量上键下载并在同一次安装中使用新版，下键或 15 秒未选则继续本地安装。完整包保留 `FC_INSTALL_V1` 布局，打包前准备 JDK 17、D8 和 Android SDK 36；安装用的 `install.dex` 和 `install.sha256` 不常驻。刷入完成请重启。

## 1.4.9 / 1415 观察后自动应用（测试版）

配套 App 1.1.8（133）。在「智能」模式设 1–5 秒检查间隔，进入「配置 → 能效中心 → 观察后自动应用」并确认。只保存 `SMART_EM=auto`，原有 `observe` 仍只比较，旧配置不会静默开启。选择「仅观察」或「关闭」即退出自动控制。守护本地决策，无需保持客户端前台。

通过负载、温度、供电、前台和采样间隔校验后，从有效比较开始，连续三次同一簇、同一基线、同一来源和负载档位、同一目标才执行。已核验的原生 EM 优先；无表簇仅在轻载且真实相邻频点降幅不超过 10% 时降档。整机观测仅供查看，绝不作为控制信号。`em_auto_streak` 为各簇最大连续次数，`em_auto_applied` 仅统计目标、模块持有和节点上限均相符的簇。详见 [ENERGY.md](ENERGY.md)。

## 1.4.7 / 1413 多代能效预览（开发版）

基于 1412，`app/api.sh energy_plan` 只读输出每簇内核 EM 曲线和四个参考点；不是跑分、不启守护。按实际节点布局识别现代 6.6/6.12、6.1 无 `performance`、5.10/5.15 `units=milliWatts` 三类 ABI；单位、成本、完整 EM 最高频和容量不可信时按簇拒绝并沿用旧策略。`SMART_EM=off` 默认，`observe` 只比较，`apply` 允许在现有智能上限内额外收紧一档。无表时可选 `SMART_PASSIVE=1` 对同一前台的匹配时间窗进行整机功耗对照，仅供观测。App 1.1.6 / 131 新增「配置 → 能效中心」原生页面，支持查看多簇曲线、切换策略和检查被动观测。App 130 没有上述开关。详见 [ENERGY.md](ENERGY.md) 和 [ENERGY-1413-COMPAT.md](ENERGY-1413-COMPAT.md)。

```sh
cd ktu
make package BASE=../1411.zip OUT=../FreqCap-1413-EM-preview-no-apk.zip
make test TEST_ARCHIVE=../FreqCap-1413-EM-preview-no-apk.zip
```

## 1.4.5 原生 App 版（基线）

模块 `powerd_freqcap` 为 **v1.4.5 / 1411**，配套原签名 App **1.1.5 / 130**。本版补回亮屏后台游戏识别：小窗抢走焦点时，只要有效游戏主进程仍在，就不重新施加本模块的日用 CPU、GPU、WALT 上限。模块不含 `webroot`，原生 API 位于 `app/api.sh`。

App 首次打开会在启动守护轮询前显示初始化：主动请求 Root，可打开系统设置启用无障碍或跳过。完成记录保存在本机，不随应用更新重置。应用清单不需要开无障碍。

「设置 → 关于」提供应用和模块 OTA：从既有 HTTPS 发布源按 `versionCode` 检查更新，按大小和服务端哈希验证下载（支持 SHA-256、兼容旧 MD5）。APK 另核对包名、版本和签名，由 Android 安装器确认；模块 ZIP 核对模块 ID 与版本后保存，交给 Root 管理器安装。系统的“允许来自此来源”仅在用户点击安装更新时引导，不在初始化时索取。

打包时只取运行依赖，裁剪发布版 `powerd` 的调试符号；附带的 App 必须与原 APK 同包名、同签名且版本与源码一致。`ktufps` 不随模块启动，用 `FPS_OUT` 可单独导出。

```sh
cd ktu
make package BASE=/path/to/固定哈希的原始底包或原生1408.zip OUT=/path/to/freqcap-module-v1.4.5-1411-app-only.zip \
    APP_APK=/path/to/已用原证书签名的FreqCap-v1.1.5-130.apk
make test TEST_ARCHIVE=/path/to/freqcap-module-v1.4.5-1411-app-only.zip
```

`APP_APK` 留空时生成不内嵌 APK 的测试包，仍只有原生 App 接口。配套 App 的 Gradle 工程在 `freqcap/`，发布时使用已有 `FREQCAP_*` 签名配置。App 包含内置无障碍前台发布器（需在系统无障碍设置中启用），守护优先读它的私有 `topapp.txt`，否则走系统 cpuset。`ktu/module/` 是另一个仅含核心和配置的独立包目录（ID `ktune`）。

## 应用清单和单应用策略

应用列表来自系统实时已安装包名，含可读取的分身及工作资料，按包名去重。可刷新、按名称或包名搜索、筛选**当前已安装且设了策略的应用**；不显示已经卸载的包名（已有策略文件保留）。图标优先 PackageManager，本地不可见时回退模块图标。点击应用行可选「黑名单 · 系统接管」，在「黑名单」筛选中集中查看或改回普通应用。命中时归还本模块持有的 CPU、GPU 与 WALT 上限，不覆盖系统或其他模块的限制；离开自动恢复原策略。选择后保存并回读，守护下一轮加载，无需重启。读取失败保留上次成功快照。

旧 `games.txt` 和 `SCENE_*_PKGS` 继续作为默认来源；新选择写入模块内 `app_policies.tsv`，同一包最终只有一个类别。「普通应用」可覆盖并清除继承分类，直接使用已配置的簇上限。配置恢复只恢复限频设置，不删除单应用覆盖。升级复制单应用覆盖文件；不访问 Kin 数据。

升级移除深睡时，若旧模块留下临时白名单账本，只在重启并完成开机后按账本撤销临时条目，不清理用户已有豁免，也不再发送强制 Doze 指令。

## 智能模式

首页「智能决策」独立于运行状态四格，显示档位、平均及最忙 CPU 负载、GPU 负载、温度和下调目标的簇数。是否生效仍以 CPU 节点读回为准。前台未知不会停掉实时智能决策，但不会用于学习；真正缺乏可信负载时回退到配置与场景上限。单核持续饱和进入中载判断，热保护不比进入前的档位放宽。系统和其他模块更低的限制不被抬高。

选择「智能」后，可在「配置 → 全局配置」关闭时段学习（`SMART_LEARN=0`），保存后热生效。关闭学习不会擦除历史，也不会关闭实时负载与温控判断；升级保留已存的时段模型。

## 兼容性

「限频」按已保存的各簇 CPU 上限和应用场景倍率运行（`LIMIT_MODE=advanced/scene`）；「智能」在相同配置上限内加入 Kin / AutoSystemBoost 的六态负载、温度和分时学习决策（`LIMIT_MODE=smart`），只有采样可靠时才继续下调，不抬高已有限制。历史 `basic` 兼容且启用场景时也应用倍率；历史 `advanced/scene` 保持原场景策略，不自动切成智能。两档命中游戏或忽略名单时只释放 KTU 持有的上限，GPU 独立于 CPU 场景倍率。「关闭限频」恢复本模块持有的上限并停止守护。切换 WALT 无须重启守护。

`app/api.sh status` 仅在状态文件的 PID、进程启动时间和 boot ID 与当前守护一致时返回该样本。App 用 `CLOCK_BOOTTIME` 对应的 `elapsedRealtime()` 判断年龄，窗口至少 12 秒、长轮询时按实际间隔 + 5 秒；成功读取文件不刷新采样时间。重启等待、样本过期和守护未运行不会沿用实时 CPU/GPU 读数。`limit_mode` 未确认时为空；进程停掉并不代表配置为关闭。旧模块兼容检测时只按 `last_seen` 对应的 `uptimeMillis()` 判龄，并提示升级。

```sh
powerd --daemon | --stop | --restart | --status | --probe | --device | --clusters | --capabilities | --once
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
| `<模块>/run/status` | 原子采样：`status_schema=2`、写入者 PID/start/boot ID、`sampled_at_boottime_ms`、`sample_interval_sec`、`cpu_policyN`（当前 kHz / 节点上限 kHz / 策略目标 kHz / 状态）及前台、WALT、GPU 读数（Hz）等 |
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

识别不写死机型：WALT cap 的 cluster 顺序由 `cpu_capacity` / `topology/cluster_id` 动态推导。没有 WALT 节点时照常使用 CPU `scaling_max_freq`，两端不显示 WALT；GPU 独立按节点探测。`powerd --capabilities` 和 `powerd --clusters` 不启动守护，也不写频率。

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

1. FreqCap 私有无障碍提示：`/data/user_de/0/com.ktwo.freqcap/files/topapp.txt`。退出、息屏或查不到可用窗口时撤销；异常退出遗留提示超过 5 秒失效，在下一轮采样回退。
2. 系统 top-app cpuset：先读 `cgroup.procs`，没有可用候选才读 `tasks`；排除输入法、WebView 沙箱和常驻通话辅助进程，只有唯一合法应用包名才采纳。多个真实候选或列表截断则显示未知。
3. 旧 FreqCap 共享 `topapp.txt` 仅在系统没有可用候选时兼容，15 秒失效，不能覆盖有效或有歧义的系统观测。

前台包名按 Android 规则校验；top-app 仅出现 `:remote` 等辅助进程时仍可报告候选，但不会仅凭它开启游戏豁免。旧共享提示也不能单独触发游戏豁免。

亮屏时，游戏焦点以外还可通过 `/proc` 确认游戏：使用有效分类名单，只认包名精确匹配的主进程，复核 PID、启动时间和非缓存状态；明确停止、冻结、退出或缓存（`oom_score_adj >= 900`）不继续豁免。系统没有暴露冻结节点时，不凭该节点缺失推断进程冻结。命中后每个守护周期重验已识别进程；未命中时最多每 3 秒全扫一次，不调用 `dumpsys`。息屏不启用后台兜底；显式「黑名单」仍是前台豁免，不会仅因其进程在后台而放开。

状态中 `fg` / `fg_src` 保留真实前台和来源，`game_pkg` 表示当前命中豁免的游戏；开小窗时两者可以不同。游戏退场后按下一轮有效探测重新计算日用上限，决不写硬件满频、最低频或节点权限。

系统豁免优先。对其他应用，单应用覆盖优先于本模块的 `powerd.conf` / `games.txt`；若旧名单重叠，则按「游戏 → 视频 → 音乐 → 社交 → 阅读 → 导航 → 相机」决定默认分类。`powerd --app-policies` 只读输出与守护同源的有效映射，不读取其他模块的配置。

## 场景策略

读取原版全部场景字段：

```ini
SCENE_ENABLED=1
# 普通应用及前台未知直接使用 CPU_PCT_* 配置上限，不额外乘默认交互倍率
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

未单独设置时采用旧名单的匹配顺序：`game → media → music → social → reading → navigation → camera → interactive`。游戏与系统豁免场景都交还 KTU 自己施加的 CPU/GPU 上限。

配置上限 = `CPU_PCT_*` × 簇最高可用频点；普通应用与前台未知的目标就是配置上限；视频、社交、阅读、息屏等明确场景的目标再乘各自 `SCENE_*_PCT`（开启场景限频时）。智能模式再取与负载、温度自适应包络中更严格者。每一步都按 `scaling_available_frequencies` **向下吸附到可用频点**。首页须分别显示两者和节点读回，不能把场景目标冒充配置上限。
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

WALT cap 写入使用完整向量、原子账本和 boot_id 校验；写入失败或数组长度/拓扑无法确认时跳过，不猜 cluster 顺序。CPU `scaling_max_freq` 的 QoS 请求可能要等内核工作队列更新才回读到目标；旧值先记为待确认，只把与请求吻合的结果同步给 WALT。日志记录实际确认、系统接管、最低频、已有限制、拓扑或节点不可用等原因。

## GPU 上限

```ini
GPU_CAP_ENABLED=0  # 手动启用：设为 1
GPU_PCT=70         # 出厂默认；升级保留现有百分比，旧配置不自动启用
```

按设备最高有效频点乘百分比并向下对齐。GPU 上限不乘 CPU 场景倍率；100% 不额外限频，触及当前最低频不施加，游戏、忽略应用及停止时只归还 KTU 的限制。GPU 没有可识别节点时不显示设置。在标准 GPU devfreq 只写 `max_freq`；KGSL 验证降序档位表后仅写 `max_pwrlevel`，不写 `max_gpuclk`/`max_clock_mhz`（它们可能走热限制请求）或 `thermal_pwrlevel`。KGSL 首页有效上限取独立档位上限与温控约束较低者。GPU 自己的账本按 boot_id 和节点身份恢复，不把外部低上限抬回硬件最高档。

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

### 帧探针采样状态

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

KTU 的前台检测只读 FreqCap 自带无障碍组件的私有提示、系统 top-app cpuset、兼容的旧 FreqCap 共享提示，不读取 Kin 的运行数据。
