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
`timeout` 打不断、`pclose` 回收不了，会把主循环永久堵死。前台改为三层零 fork 来源：

1. `run/app_state` 推送（App 上报，`FG_PUSH_TTL_MS` 内绝对信任，跳过所有本地检测）；
2. `/dev/cpuset/top-app` 直读（`cgroup.procs` → `tasks` → `/proc/<pid>/cmdline`，
   `FG_CPUSET_TTL_MS` 缓存，空结果也缓存；桌面/输入法/systemui/无障碍进黑名单）；
3. `last_good` + 进程存活（`FG_LASTGOOD_SEC` 窗口，扫 `/proc/<pid>/cmdline`）。

`FG_BACKEND=dumpsys`（或 `FG_DUMPSYS=1`）是特殊 ROM 的逃生门；只有它开启时，
窗口栈兜底（`detect_visible_game_pkg`）与小窗守卫（`FG_FREEFORM_GUARD`）才生效。
cpuset 模式下的小窗/分屏由「游戏进程仍在 top-app + `GAME_KEEP_BG`」覆盖，
不再依赖窗口几何。

回归：`tests/test_foreground.cpp` 用临时目录造 cpuset/proc 结构，覆盖黑名单、
tasks 回退、`want_found`、进程存活与 TTL 缓存，不需要真机。
