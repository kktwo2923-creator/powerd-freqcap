// 基线内核参数（对齐 CSet/Scene 系 profile 里的 [BASELINE_INIT] 段）。
//
// 目的：把"开机/启动时要写一次"的调度器基线（EAS/WALT 开关、input_boost 等）
// 从 shell 脚本搬进引擎，写之前记旧值，退出时还原（可关）。
//
// 文件格式（就是常见的 ini 片段，直接照抄别人的 profile 也能用）：
//
//   EXT_SCH_LOG = 0                       # 段外的标量：忽略（不是节点路径）
//
//   [BASELINE_INIT]
//   /proc/sys/kernel/sched_energy_aware=1
//   /proc/sys/walt/input_boost/input_boost_ms=80
//   /proc/sys/walt/input_boost/input_boost_freq=864000 0 0 0 0 0 0 0
//
// 规则：
//   * 只允许写 /proc/sys/** ；/sys/** 需要显式打开 BASELINE_INIT_ALLOW_SYS；
//     其它路径一律拒绝（不碰 /system、/data 之类）；
//   * 值按原样写入（保留空格，多值节点靠空格分隔）；
//   * 写失败不致命：逐条告警，剩下的继续；
//   * 正常退出时按 BASELINE_INIT_RESTORE 还原成写之前的值。
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace powerd {

struct BaselineEntry {
  std::string path;   // /proc/sys/... 或 /sys/...
  std::string value;  // 原样字符串
};

struct BaselineOptions {
  bool allow_sys = false;   // 是否允许写 /sys/**
  bool dry_run = false;
  std::string root;         // 测试用：空 = 真实根；否则拼在路径前面
};

// 解析文件内容：只取 [BASELINE_INIT]（大小写不敏感）段里的 "路径 = 值"；
// 段外的非路径键（如 EXT_SCH_LOG）直接忽略。
std::vector<BaselineEntry> parse_baseline_text(const std::string& text);

// 读文件解析；文件不存在返回空
std::vector<BaselineEntry> load_baseline_file(const std::string& path);

struct BaselineResult {
  int applied = 0;
  int failed = 0;
  int skipped = 0;
  std::vector<std::pair<std::string, std::string>> saved;  // path -> 旧值（空 = 原来不存在）
};

// 逐条写入，记录旧值。返回写了多少条。
BaselineResult apply_baseline(const std::vector<BaselineEntry>& entries,
                              const BaselineOptions& opt);

// 按 saved 还原（只还原曾经成功写过的）
BaselineResult restore_baseline(const BaselineResult& applied, const BaselineOptions& opt);

// 路径是否允许写（供测试）
bool baseline_path_allowed(const std::string& path, bool allow_sys);

}  // namespace powerd
