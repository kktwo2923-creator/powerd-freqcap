# KTU —— 自适配动态限频的极简核心

`ktu` 是 [自适配动态限频](./) 的 `bin/powerd` **替代实现**，只保留一件事：

> 监测 `scaling_max_freq`，高于设定的百分比就压回。不改权限，不碰其他节点。

## 为什么

原版 powerd 功能很多（FAS 帧感知、辅助调速器、深度睡眠、GPU 封顶、耗电画像……）。
KTU 砍掉全部附加能力，只留「限频」与「场景」两条主线，静态二进制 ~475KB，逻辑全部可读。

## 兼容性

完全兼容原版 powerd 的命令行与配置文件，因此**原版 App / WebUI 无需任何改动**即可驱动 KTU：

```sh
powerd --daemon | --stop | --status | --probe | --once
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
| `<模块>/powerd.log` | `[YYYY-MM-DD HH:MM:SS] 消息` |

## 前台检测与应用策略

优先级与 Kin 对齐：

1. Kin 无障碍推送：`/sdcard/Android/Kin/topapp.txt` 及共享存储别名。
2. FreqCap 自带无障碍推送：`/sdcard/Android/FreqCap/topapp.txt` 及共享存储别名。
3. top-app cpuset：先读 `cgroup.procs`，节点缺失/空时才读 `tasks`；只有唯一合法应用包名才采纳，多候选或截断均判未知。

推送新鲜度 15 秒，包名按 Kin `PackageName.hpp` 校验，并剥离 `:remote` 子进程名。桌面、输入法及模块黑名单应用被识别为明确黑名单，不继承上一个应用的场景。

应用策略场景优先级为「游戏 → 视频 → 音乐 → 社交 → 阅读 → 导航 → 相机 → 交互」。若 Kin 的 `perapp_powermode.txt` 存在，`game_* / video / music / social / reading` 画像优先于本模块场景名单；Kin 游戏画像不受日用频率封顶。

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

## 构建

```sh
make            # 产出 powerd，静态 aarch64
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

## 与 Kin 的关系

KTU 是独立的 `ktune` 核心，但复用了 Kin 已验证的前台观测语义，并在 Kin 的 `perapp_powermode.txt` 存在时读取其中的应用画像分类；不写 Kin 的任何控制节点，也不依赖 Kin 守护进程运行。
