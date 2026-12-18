<div align="center">

# 动态智能限频 — Adaptive Frequency Capping for Android

Module and app: **1.5.0 (1500)**. The module ID `powerd_freqcap` and Android package `com.ktwo.freqcap` are unchanged.

**Cap CPU clusters and GPU by scenario**: low caps at idle for battery and thermals, automatic hand-back to the system in games and heavy loads, grace-period restore on exit.

[![License](https://img.shields.io/badge/license-GPL--3.0-blue.svg)](LICENSE)
[![Android](https://img.shields.io/badge/Android-11%2B-3DDC84.svg)](#requirements)
[![Root](https://img.shields.io/badge/KernelSU%20%7C%20Magisk%20%7C%20APatch-supported-black.svg)](#requirements)
[![Arch](https://img.shields.io/badge/arch-arm64--v8a-informational.svg)](#requirements)

[简体中文](README.md) · English

</div>

---

## What it is

FreqCap is a root-level frequency manager for Android (KernelSU / Magisk / APatch). It does one thing only: **write an upper bound for each CPU cluster and the GPU**, and make every write reversible.

- Caps clusters (prime / gold+ / gold / little) and GPU by percentage, cutting idle and light-load power and heat.
- Detects games and heavy loads, then **releases only the caps it owns**, handing frequency control back to the system.
- Applies per-scenario multipliers (video / music / social / reading / navigation / camera / screen-off).
- Supports per-app policy overrides, an adaptive "smart" mode, Qualcomm WALT cluster caps, and GPU level caps.

The daemon is written in C, statically linked for aarch64, with no third-party runtime dependencies. The companion app is Kotlin + Jetpack Compose.

## Features

- **Cap-only, fully reversible** — writes `scaling_max_freq` (GPU: KGSL `max_pwrlevel` or devfreq `max_freq`) and nothing else: no min-freq changes, no governor changes, no permission takeover. Every write is journaled and restored only if the node still holds the value this module wrote. Stricter external or thermal limits always win.
- **Three modes** — `scene` (scenario multipliers), `smart` (six-state FSM with load / thermal / time-of-day learning, only ever lowering within the configured cap), `off`.
- **Scenario multipliers** for video, music, social, reading, navigation, camera and screen-off; normal apps use the configured cap directly.
- **Per-app policy and blacklist** — set a policy in Apps. A foreground blacklisted app returns only FreqCap-owned CPU, GPU and WALT limits to the system; leaving reapplies the policy. Choices in `app_policies.tsv` are hot-reloaded.
- **Three-tier foreground detection, zero forks** — accessibility push (`topapp.txt` with freshness checks) → `/dev/cpuset/top-app` → last-known-good. `dumpsys` is never used by default (WindowManager binder can stall in D state during fullscreen games).
- **WALT native cluster cap** — maps cpufreq policies to WALT clusters via topology and writes the whole vector atomically; backs off as soon as anything else changes it.
- **GPU caps** — KGSL writes `max_pwrlevel` only (avoiding `max_gpuclk`'s thermal QoS path); standard devfreq writes `max_freq`.
- **Frequency snapping** — every target is snapped *down* to a real `scaling_available_frequencies` entry so the kernel cannot round it up.
- **App** — first-run setup (root request, optional accessibility), four-tile home, app policy editor, OTA for module and app with hash and signature checks.
- **ktufps** — cross-ROM frame-submission probe (tracefs / eBPF) built from the target's own `libgui.so` symbols. Standalone diagnostic; never started by the daemon.

## Layout

| Path | Description |
|---|---|
| `ktu/` | Current native core (C, static aarch64): daemon, policies, in-module API (`app_api/`), frame probe (`tools/`), tests, standalone module skeleton |
| `freqcap/` | Android app (Kotlin / Compose): UI, data layer, root shell channel |
| `dore/` | Earlier C++ daemon (complete v1.3.x implementation, CMake + tests), kept as algorithm/spec reference |

The repository ships **source only** — release binaries, historical module archives and upstream third-party bundles are not tracked (see [.gitignore](.gitignore) and [NOTICE.md](NOTICE.md)). To build the minimal standalone module, copy the `powerd` (and optionally `ktufps`) produced by `make` into `ktu/module/bin/` and zip that directory.

## Requirements

| Item | Requirement |
|---|---|
| OS | Android 11+ (`minSdk 30`; core verified on Android 14 and 17) |
| Root | KernelSU, Magisk or APatch |
| ABI | arm64-v8a |
| SoC | Snapdragon 8 series (KGSL + WALT caps); Dimensity and others use `scaling_max_freq` only |
| Build (core) | `gcc` (musl or glibc, static), `make`, `python3` |
| Build (app) | JDK 17, Android SDK 36, Gradle wrapper included |

## Install

1. Get the module ZIP (a [release](https://github.com/kktwo2923-creator/powerd-freqcap/releases) asset, or build it yourself — see below), flash it in KernelSU / Magisk / APatch and reboot.
2. Open the FreqCap app, grant root on first run, optionally enable the accessibility service for accurate foreground detection.
3. Pick a mode and per-cluster/GPU caps on the home screen — changes apply immediately.

## Build

```sh
# Native core: powerd + ktufps
cd ktu && make && make test

# Module package (original ZIP or native build 1408/1411; SHA-256 pinned in package.py)
# 1413 preview: modern / 6.1 / legacy EM layouts, SMART_EM=off by default; see ktu/ENERGY.md.
cd ktu && make package BASE=/path/to/base.zip OUT=/path/to/module.zip APP_APK=/path/to/signed.apk

# Android app (release signing via FREQCAP_KEYSTORE / FREQCAP_STORE_PASSWORD / FREQCAP_KEY_PASSWORD)
cd freqcap && ./gradlew :app:assembleRelease

# Earlier C++ core
cd dore && cmake -S . -B build && cmake --build build && ctest --test-dir build
```

`make test` needs no root and never writes to real frequency nodes: GPU, WALT and frequency tables are injected through wrappers and fixture directories.

## Status files

`<module>/run/status` (atomic sample: schema, writer PID/start/boot ID, per-policy current / node ceiling / policy target / state, foreground, WALT, GPU), `<module>/run/device`, `<module>/state`, `<module>/powerd.log`. The app reads the same data through the in-module `app/api.sh`; a sample is considered live only if PID, process start time and boot ID all match.

## License

GNU General Public License v3.0 — see [LICENSE](LICENSE). Third-party code and trademarks: [NOTICE.md](NOTICE.md).

## Credits

- [AutoSystemBoost](https://github.com/krilikd-factory/AutoSystemBoost) (MIT) — six-state FSM, frequency envelope, time-of-day bucketing and session learning behind smart mode;
- Kin / Kin-Daemon — reference for foreground priority, screen transitions, load hysteresis and thermal decisions;
- [Soc-Freqcap](https://github.com/Mess1on/Soc-Freqcap) — the module shape and configuration vocabulary this project started from.
