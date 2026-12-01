# powerd-core

## Native build
```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

## Android/NDK cross compile
No NDK is bundled or required on the host repository. Install an Android NDK in CI or SDK, then:
```sh
cmake -S . -B build-android -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/android.toolchain.cmake \
  -DANDROID_NDK=/opt/android-ndk -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-26 -DCMAKE_BUILD_TYPE=Release
cmake --build build-android --target powerd-core
```
The toolchain also honors `ANDROID_NDK_HOME`/`ANDROID_NDK`. Runtime writes remain platform-owned; use dry-run executors when SELinux/sysfs access is unavailable.

## fas-rs v1.2.5 compatibility
The process adapter invokes `fas-rs run <run-dir>/fas-games.toml` and emits the same command in `fas.cmd`. TOML generation is exposed by `generate_fas_games_toml()`. Foreground detection and GPU/governor actions are abstract interfaces; `EnvironmentForegroundProvider`, `DryRunGovernorExecutor`, and `DryRunGpuExecutor` provide safe integration/test implementations.

## 前台检测 v2（对齐 Kin v1.1b / 261129）

`powerd` 默认不再执行 `dumpsys`：游戏全屏时 WindowManager 的 binder 会进 D 态，
`timeout` 打不断、`pclose` 回收不了，会把主循环永久堵死。前台检测采用 Kin 方案：

0. **无障碍服务写入的 `topapp.txt` 是权威来源**：模块自带「限频前台检测」组件
   （`com.ktwo.freqcap.a11y`，刷模块时自动安装，需在 系统设置→无障碍 里启用）写
   `/sdcard/Android/FreqCap/topapp.txt`；也兼容 Kin 的 `/sdcard/Android/Kin/topapp.txt`，
   都按文件 mtime 判新鲜（`FG_PUSH_TTL_MS`）。只认真实写入，所以无障碍被杀后
   旧值不会一直被当成新鲜；内容必须通过 Kin 同款包名校验。
   推送是黑名单（桌面/输入法）时不盲目回退 cpuset 取任意包，只允许 cpuset 证实的已知游戏。

三层零 fork 兜底来源（无新鲜推送时，按优先级）：

1. cpuset 直读，语义与 Kin `Utils::getTopAppFast` 一致：`cgroup.procs` 优先、`tasks` 兜底，
   取列表中**最后一个**合法 Android 包名（段首必须是字母，含 `/` 的二进制路径不算包名），
   `:子进程` 后缀剥掉。`FG_CPUSET_TTL_MS` 缓存，空结果也缓存。黑名单包名照原样返回
   （`src=kin_top_app_cpuset_blacklist`），由上层判定 idle，避免「真的没前台」和
   「前台是输入法」混为一谈。
   路径默认自动探测 `/dev/cpuset/top-app` → `/sys/fs/cgroup/top-app` → foreground 组，
   可用 `FG_CPUSET_DIR` / `FG_CPUSET_PROCS` / `FG_CPUSET_TASKS` / `FG_PROC_ROOT` 覆盖。
   列表超过 64KB 视为不可信（`ambiguous`），不把截断结果当答案。
2. `run/app_state`（兼容旧 App 的附加通道：root 属主、包名合法、枚举值合法，否则整份作废）。
3. `last_good` + 进程存活（`FG_LASTGOOD_SEC` 窗口，扫 `/proc/<pid>/cmdline`）。

`FG_BACKEND=dumpsys`（或 `FG_DUMPSYS=1`）是特殊 ROM 的逃生门；只有它开启时，
窗口栈兜底（`detect_visible_game_pkg`）与小窗守卫（`FG_FREEFORM_GUARD`）才生效。
默认路径下小窗/分屏由「无障碍推送仍是主应用」+ `GAME_KEEP_BG` 覆盖，不依赖窗口几何。

回归：`tests/test_foreground.cpp` 用临时目录造 cpuset/proc 结构与 topapp.txt，覆盖黑名单、
tasks 回退、`want_found`、进程存活与 TTL 缓存，不需要真机。
