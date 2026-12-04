# KTU —— 自适配动态限频的极简核心

`ktu` 是 [自适配动态限频](./) 的 `bin/powerd` **替代实现**，只保留一件事：

> 监测 `scaling_max_freq`，高于设定的百分比就压回。不改权限，不碰其他节点。

## 为什么

原版 powerd 功能很多（FAS 帧感知、辅助调速器、深度睡眠、GPU 封顶、耗电画像……）。
KTU 砍掉全部附加能力，只留「限频」与「场景」两条主线，静态二进制 ~596KB，逻辑全部可读。

## 兼容性

完全兼容原版 powerd 的命令行与配置文件，因此**原版 App / WebUI 无需任何改动**即可驱动 KTU：

```sh
powerd --daemon | --stop | --status | --probe | --device | --once
       --config PATH | --set KEY=VALUE | --dry-run | --log-level
```

状态输出同样对齐：

| 文件 | 格式 |
|---|---|
| `<模块>/state` | `running` / `stopped` |
| `<模块>/powerd.lock/pid` | `<pid> <starttime>` |
| `<模块>/run/app_fg` | `<epoch> <pkg> <sleeping>` |
| `<模块>/run/fg` | `<pkg>\t<src>\t<game\|normal>` |
| `<模块>/run/status` | `state= / fg= / scene= / engine= / gpu_result=` |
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


## 全机型帧探针（ktufps）

`libgui.so` 的 `queueBuffer` 符号在不同 Android 版本/ROM 上会改名、拆分或换签名，固定符号的 uprobe 在 Android 17 上会直接失效。`ktufps` 改为：

1. 解析本机 `/system/lib64/libgui.so` 的 ELF 符号表；
2. 按优先级找 `queueBufferInternal` → `hook_queueBuffer` → 旧 `Surface::queueBuffer`；
3. 把符号地址换算成文件偏移，直接在该偏移挂 uprobe；
4. 默认用 tracefs uprobe（兼容面最广），可选 eBPF（perf uprobe + ringbuf）。

```sh
ktufps --symbols          # 列出本机实际可用的 queueBuffer 符号与偏移
ktufps <pid> [秒]         # 默认 tracefs，按 RenderThread 统计 fps/frametime
ktufps <pid> [秒] --ebpf  # eBPF perf uprobe + ringbuf 后端
```

输出示例（Android 17 / 一加 15，亮灭屏动画）：

```text
symbol score=100 off=0x171498 _ZN7android7Surface19queueBufferInternalEP13ANativeWindowP19ANativeWindowBufferi
attached pid=6998 backend=tracefs
fps=126.2 ev=130 avg=7.93ms p95=11ms tid=8059
```

适用范围：

- 64 位 Android，内核提供 tracefs uprobe（4.4+ 通常具备）；
- 目标 ROM 的 `libgui.so` 里存在上述任一 `queueBuffer` 符号；
- eBPF 后端额外要求 `CONFIG_BPF_SYSCALL` / `CONFIG_BPF_EVENTS` / `CONFIG_UPROBE_EVENTS` / BTF，以及 root；
- 不依赖机型白名单：符号名、偏移、库路径都从当前 ROM 现场解析。

`ktufps` 是独立工具，不改变 `powerd` 的限频逻辑；需要帧感知接管时可由上层读取它的输出。

## 构建

```sh
make            # 产出 powerd + ktufps，静态 aarch64
```

只依赖 gcc 与 libc，无 libbpf、无 BPF。

## 部署

把产出的 `powerd` 覆盖到 `<模块>/bin/powerd` 即可。**注意**：守护进程运行时该文件被占用，必须先停再替换：

```sh
curl -o bin/powerd.new <url>
kill -TERM $(pidof powerd)
mv -f bin/powerd.new bin/powerd
chmod 755 bin/powerd
./service.sh
```

## 前台数据源

KTU 只读取 FreqCap 自带无障碍组件写入的 `FreqCap/topapp.txt`、本模块 `games.txt` 与系统 cpuset；不读取其他模块或应用的文件。
