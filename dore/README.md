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
