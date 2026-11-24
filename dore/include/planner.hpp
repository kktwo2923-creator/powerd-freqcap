// 统一频率规划 + 唯一 sysfs 写入执行器
#pragma once
#include <map>
#include <string>
#include <vector>
#include "game_state.hpp"
#include "sampler.hpp"
namespace powerd {
// 规划模式：由游戏状态机状态收敛而来
enum class PolicyMode { kNormal, kScene, kGameFas, kGameSystem };
// 单个 policy 的最终频率计划
struct PolicyPlan {
  std::string policy;
  long hardware_max = 0;  // 硬件上限
  long hardware_min = 0;  // 硬件最小频率
  long aux_cap = 0;       // AUX 控制器给出的上限
  long daily_cap = 0;     // 日用封顶（CPU_PCT_* 按簇换算）
  long game_cap = 0;      // 游戏态附加上限（game_fas 使用）
  long scene_cap = 0;     // Scene 层给出的硬上限（场景封顶）
  long final_max = 0;     // 唯一写入值
  long final_min = 0;
  bool has_write = false; // 是否有有效目标需要写入
  PolicyMode mode = PolicyMode::kNormal;
};
// 将状态机状态 + 各来源上限收敛为唯一 PolicyPlan（纯计算，不写设备）
PolicyPlan make_policy_plan(const std::string& policy, long hardware_max, long aux_cap,
                            long game_cap, long scene_cap, GameState state);
// Compatibility overload without a scene cap.
PolicyPlan make_policy_plan(const std::string& policy, long hardware_max, long aux_cap,
                            long game_cap, GameState state);
// 统一规划：多来源收敛为唯一 final_max
class UnifiedPlanner {
 public:
  bool plan(const std::vector<PolicyPlan>& inputs, std::vector<PolicyPlan>* out);
};

// 日用封顶参数（对应 APP 的 CPU_PCT_*）
struct DailyCapParams {
  int pct_big = 44;     // 最高频簇（prime）
  int pct_mid2 = 50;
  int pct_mid = 48;
  int pct_little = 60;  // 最低频簇
};

// 按簇分档计算每个 policy 的日用封顶（与 v1.2.5 CPU_PCT_* 逻辑一致）
std::vector<PolicyPlan> compute_daily_caps(const std::vector<CpuPolicy>& policies,
                                           const DailyCapParams& params);
// 唯一写入点：写 scaling_max_freq，支持 dry-run、回读验证与写节流
class SysfsExecutor {
 public:
  SysfsExecutor(bool dry_run = false,
                const std::string& cpufreq_root = "/sys/devices/system/cpu/cpufreq")
      : dry_run_(dry_run), cpufreq_root_(cpufreq_root) {}
  void set_dry_run(bool v) { dry_run_ = v; }
  bool dry_run() const { return dry_run_; }
  const std::string& cpufreq_root() const { return cpufreq_root_; }
  bool write_max_freq(const std::string& policy, long value, long current_max);
  bool restore_max_freq(const std::string& policy, long original);
  // 写 scaling_min_freq（Scene/FAS 的关键簇 min=max 写入需要它）
  bool write_min_freq(const std::string& policy, long value, long current_min);
  // 只抬不压的 min 写入：当前节点值已经 >= value 时什么都不做（不把厂商抬高的
  // 下限压回去 —— 8E5 限频模块实测：压回会掐断厂商的瞬时 boost，且 10s 内必被改回）。
  bool write_min_if_higher(const std::string& policy, long value);
  // 释放 min 锁定：min 回硬件最低频（fas-rs reset 的 min=freqs.first()）
  bool restore_min_freq(const std::string& policy, long hardware_min);
  // 关键簇写入：min=max=value（fas-rs cpu_info::write_freq 的 critical_policy 分支）。
  // 内核要求 min ≤ max，所以 min 高于目标时先降 min，再写 max，最后把 min 抬到目标。
  bool lock_min_max(const std::string& policy, long value, long current_min,
                    long current_max);
  long write_count() const { return write_count_; }
  long skip_count() const { return skip_count_; }
  long error_count() const { return error_count_; }
 private:
  bool dry_run_ = false;
  std::string cpufreq_root_;
  // 只写 scaling_max_freq —— scaling_min_freq 一律不动（用户明确要求只设 max）。
  // 这里只记录"上次日志里报过的目标值"，同一目标重复失败只记一条，避免刷屏。
  std::map<std::string, long> fail_logged_;
  long write_count_ = 0, skip_count_ = 0, error_count_ = 0;
};
std::string scaling_max_freq_path(const std::string& policy,
                                  const std::string& cpufreq_root = "/sys/devices/system/cpu/cpufreq");
std::string scaling_min_freq_path(const std::string& policy,
                                  const std::string& cpufreq_root = "/sys/devices/system/cpu/cpufreq");
}  // namespace powerd
