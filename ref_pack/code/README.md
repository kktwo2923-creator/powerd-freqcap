# code/ 说明：6 个可直接用的脚本

全部 POSIX sh（Android toybox 兼容），已过 `sh -n`，并在模拟环境跑通主流程。
默认路径按你的模块结构（`/data/adb/modules/powerd_freqcap`），可用环境变量覆盖。

| 脚本 | 作用 | 建议接入点 |
|---|---|---|
| `rq_freq_align.sh` | 目标频率 → 向上对齐本机频点 | `bin/powerd` 的 `clamp_cpu_max()` 之前；shell 引擎里 `clamp_cpu_max()` 内 |
| `rq_cpuset_guard.sh` | cpuset 安全写入（最小核数 + CPU0 + 回读 + 恢复） | 任何写 `/dev/cpuset/*/cpus` 的地方 |
| `rq_snapshot.sh` | 节点快照 / 校验 / 恢复（一份 manifest 三种用途） | `snapshot_limits()` / `restore_*()` 的替代或补充 |
| `rq_state_writer.sh` | 原子写 status（stseq / end=1 / ts） | 每拍写 `run/status` 的地方 |
| `rq_cmd_channel.sh` | 命令信箱（App → 引擎，白名单 + rename 抢占） | 主循环开头，每拍调用一次 |
| `rq_recover_on_boot.sh` | 开机检测"脏退出"并恢复 | `service.sh` 最前面 |
| `topo_probe.sh` | **P0-1** CPU 拓扑验证（related_cpus 解析/重叠/遗漏/频点表）+ **P0-2** 上限校准 | `detect_cpu_caps()` 之前 |
| `test_topo.sh` | 上面那个的假 sysfs 测试（11 个用例，不需要真机） | `sh test_topo.sh` |
| `p1_limits.sh` | **P1**：提议-取最小 / 写前留底+回读+单点回滚 / 厂商改写纠回（退避+停手） | `sh p1_limits.sh selftest` |

---

## 接入顺序（与 `01` 的 P0~P7 对应）

### P0：先上保护

```sh
# service.sh 最前面
sh "$MODDIR/code/rq_recover_on_boot.sh" >>"$LOG" 2>&1

# 引擎启动、第一次写任何节点之前：快照
sh "$MODDIR/code/rq_snapshot.sh" create \
    /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq \
    /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq \
    /sys/devices/system/cpu/cpufreq/policy7/scaling_max_freq \
    /dev/cpuset/top-app/cpus \
    /dev/cpuset/foreground/cpus >>"$LOG" 2>&1

# 停机（powerd.sh stop / uninstall.sh）
sh "$MODDIR/code/rq_cpuset_guard.sh" restore-all
sh "$MODDIR/code/rq_snapshot.sh" restore
sh "$MODDIR/code/rq_snapshot.sh" verify     # 打印 RESTORE_OK / RESTORE_FAILED
```

### P1：频点对齐

```sh
# 你的目标频率（MHz→kHz）算出来后
out=$(sh "$MODDIR/code/rq_freq_align.sh" /sys/devices/system/cpu/cpufreq/policy4 2400000)
real=${out% *}; src=${out#* }
[ "$real" = 0 ] && { log "align failed, 本拍不写"; return; }
log "target=2400000 real=$real src=$src"
```

### P4/P5：状态与命令

```sh
# 每拍结尾
{
  printf 'scene=%s\n' "$SCENE"
  printf 'stage=%s\n' "$STAGE"
  printf 'target_big=%s\n' "$TARGET_BIG"
  printf 'real_big=%s\n'   "$(cat /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq 2>/dev/null)"
} | sh "$MODDIR/code/rq_state_writer.sh" >>"$LOG" 2>&1

# 每拍开头
sh "$MODDIR/code/rq_cmd_channel.sh" >>"$LOG" 2>&1
```

---

## 自测（不碰真机内核）

```sh
# 频点对齐
mkdir -p /tmp/t/pol && echo "1708000 2112000 2500000" > /tmp/t/pol/scaling_available_frequencies
sh rq_freq_align.sh /tmp/t/pol 2400000      # → 2500000 avail

# cpuset 保护（用假目录）
mkdir -p /tmp/t/cpuset/top-app /tmp/t/run && echo "0-7" > /tmp/t/cpuset/top-app/cpus
RQ_CPUSET_BASE=/tmp/t/cpuset RQ_RUN_DIR=/tmp/t/run sh rq_cpuset_guard.sh set top-app 0-3

# 状态写入
printf 'scene=game\n' | RQ_STATE=/tmp/t/status sh rq_state_writer.sh && cat /tmp/t/status

# 命令信箱
mkdir -p /tmp/t/run && printf 'pct big 70\nrm -rf /\n' > /tmp/t/run/cmd
RQ_RUN_DIR=/tmp/t/run RQ_LOG=/tmp/t/log sh rq_cmd_channel.sh

# 快照（自测开关 RQ_SNAP_ALLOW_EXTRA，生产别设）
RQ_SNAP_ALLOW_EXTRA=/tmp/t/nodes RQ_RUN_DIR=/tmp/t/run sh rq_snapshot.sh create /tmp/t/nodes/cpus
```

---

## 注意

- `rq_cmd_channel.sh` 的动词白名单是**最小集**，你要支持 `procs/pinfo/pkill` 之类，
  按 `04-状态与命令协议.md` 第 4 节的参数规则自己加，别直接放开。
- 这些脚本是"参考实现 + 可跑通"，不是最终生产代码：
  `bin/powerd` 是 C++，建议把同样的逻辑搬进去（脚本 fork 开销在 3s 循环里可接受，
  但如果你的 `INTERVAL` 调到 1s 以下，就别每拍 fork 了）。
- `rq_state_writer.sh` 每拍都会 `mv`，在低端机上是几十微秒级，可接受；
  如果你要更省，直接在 `powerd` 里 `write()+rename()`。
