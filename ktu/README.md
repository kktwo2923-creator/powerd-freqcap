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

## 前台检测

三级来源，优先级从高到低：

```
① 无障碍推送          /sdcard/Android/FreqCap/topapp.txt   （TTL 15 秒）
② 内核 top-app 兜底   /dev/cpuset/top-app/cgroup.procs
                     → /proc/<pid>/cmdline → 包名
③ inotify 只做通知    推送目录 + cgroup.procs 变化时唤醒主循环
```

cgroup 兜底遵循 Kin 的语义：**只有唯一候选才采纳**，多候选报未知，避免上一个 App 的残留进程被误判成前台。
包名校验要求至少两段（含点号），过滤 `python3`、`sh` 之类的非包名进程。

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

匹配顺序：`media → music → social → reading → nav → camera → games（不限制）→ interactive`

最终上限 = `CPU_PCT_*`（按簇）× `SCENE_*_PCT`（按场景），并 **向下吸附到 `scaling_available_frequencies` 档位**。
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

KTU 用于 `powerd_freqcap` 模块，**不读取 Kin 的任何文件**。两个模块各自独立。
