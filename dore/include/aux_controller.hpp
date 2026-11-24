// AUX 控制器：3:1 平滑、阈值升降档、最小驻留、按 policy 独立调档
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "sampler.hpp"

namespace powerd {

// AUX 参数（对应 v1.2.5 powerd.conf 键）
struct AuxParams {
  bool enabled = true;
  int up = 70;        // AUX_UP：升档阈值（负载百分比）
  int down = 40;      // AUX_DOWN：降档阈值
  int floor_pct = 30; // AUX_FLOOR：最低驻留档位百分比（0 表示不限制）
  int step_up = 1;    // AUX_STEP_UP：升档步数（负载 >= up+10 时翻倍）
  int step_down = 1;  // AUX_STEP_DOWN：降档步数
  int hyst = 0;       // AUX_HYST：降档滞回，>0 时负载需 <= down-hyst 才降档
  int sample_ms = 2000;     // AUX_SAMPLE_MS：采样周期
  int min_dwell_ms = 4000;  // AUX_MIN_DWELL_SEC*1000：最小驻留
  int smooth_num = 3;       // 平滑比：旧值权重
  int smooth_den = 4;      // 平滑比：旧值权重+新值权重（3:1）
  int prime_bias = 5;       // AUX_PRIME_BIAS：prime 簇升档阈值上浮百分比（大核更难被抬）
  int temp_c = 0;           // AUX_TEMP_C：CPU 超过该温度无条件降档（0 表示不启用）

  // ---- P5：动态调频（对齐 Scene：min/max 一起动，且限制变化速率）----
  bool dyn_min = false;     // AUX_DYN_MIN：同时写 scaling_min_freq（动态下限）
  int min_ratio = 60;       // AUX_MIN_RATIO：min = 目标 × ratio%（默认值）
  int min_ratio_prime = 50; // AUX_MIN_RATIO_PRIME：大核下限更松（省电优先）
  int min_ratio_mid = 60;   // AUX_MIN_RATIO_MID
  int min_ratio_little = 70;// AUX_MIN_RATIO_LITTLE：小核下限更贴近目标（响应优先）
  int ramp_up_mhz = 600;    // AUX_RAMP_UP_MHZ：每秒最多升多少 MHz
  int ramp_down_mhz = 300;  // AUX_RAMP_DOWN_MHZ：每秒最多降多少 MHz

  // ---- 对齐 Scene limiter：按负载连续映射每簇上限（不再离散跳档）----
  bool scene_mode = true;   // AUX_MODE=scene（默认）| step（旧阈值步进）
  int load_low = 35;        // AUX_LOAD_LOW：<= 该负载 -> 目标 = 封顶 × pct_low
  int load_mid = 60;        // AUX_LOAD_MID
  int load_high = 85;       // AUX_LOAD_HIGH：>= 该负载 -> 目标 = 封顶 × pct_high
  int pct_low = 45;         // AUX_PCT_LOW
  int pct_mid = 70;         // AUX_PCT_MID
  int pct_high = 100;       // AUX_PCT_HIGH
  // ---- 实战护栏（来自 8E5 接力/限频模块的教训）----
  bool min_floor_only = true;   // AUX_MIN_FLOOR_ONLY：min 只抬不压
  bool gov_guard = true;        // AUX_GOV_GUARD：powersave/userspace 下不写 min
};

// 单个 policy 的 AUX 状态
struct AuxPolicyState {
  std::string policy;
  bool is_prime = false;     // 硬件最高频所在簇（大核）：升档阈值按 AUX_PRIME_BIAS 上浮
  std::vector<long> freqs;   // 频率表（降序）
  std::vector<int> cpus;
  int cap_index = 0;         // 允许的最高档位索引（0 = 最高频）
  int floor_index = 0;       // 允许的最低档位索引
  int current_index = 0;     // 当前档位索引
  int smooth_load = -1;      // 平滑负载（-1 = 尚无采样）
  long last_change_ms = 0;   // 上次换档时间戳（ms）
  long applied_max = 0;      // 上次写入的 max freq
  // ---- P5 ----
  int cluster = 1;           // 0=little 1=mid 2=prime（决定 min_ratio）
  long applied = 0;          // 速率受限后的连续目标频率（kHz，未吸附）
  long target_min = 0;       // 动态下限（0 = 不写 min）
  long last_slew_ms = 0;     // 上次速率受限的时间戳
};

// 便于外部使用的轻量目标描述
struct PolicyPlanTarget {
  std::string policy;
  long target_max = 0;
  int index = 0;
  int smooth_load = 0;
  bool changed = false;
  long target_min = 0;   // P5：动态下限（0 = 不写 scaling_min_freq）
};

// AUX 控制器
class AuxController {
 public:
  void configure(const AuxParams& p) { params_ = p; }
  const AuxParams& params() const { return params_; }

  // 载入 policy 列表并初始化状态（读频率表与 affected_cpus）
  void init_policies(const std::vector<CpuPolicy>& policies);
  // 每个 policy 的日用封顶（CPU_PCT_* 换算）：AUX 上限受它约束，floor 也按它计算
  void set_policy_tops(const std::map<std::string, long>& tops) { policy_tops_ = tops; }


  // 执行一次 tick：计算负载、平滑、判断升降档，更新各 policy 的目标上限。
  // now_ms 为单调时钟毫秒。
  // temperature_c：CPU 温度（℃），<=0 表示未知；>= AUX_TEMP_C 时无条件逐档下降
  void tick(const CpuUtilSampler& sampler, long now_ms, int temperature_c = 0);

  // 当前各 policy 的目标上限（频率值）
  std::vector<PolicyPlanTarget> targets() const;

  // 外部事件：游戏态/风驰接管 → 暂停 AUX
  void set_suspended(bool v) { suspended_ = v; }
  bool suspended() const { return suspended_; }

  // 恢复所有 policy 到硬件最大（退出 AUX）
  void reset_to_hardware_max();

  const std::vector<AuxPolicyState>& states() const { return states_; }

  // 供测试：直接设置某 policy 的频率表
  void debug_set_policy(const std::string& name, const std::vector<long>& freqs,
                        const std::vector<int>& cpus);

 private:
  // 速率受限地把 applied 挪向当前档位频率，并算出动态下限
  void apply_slew(AuxPolicyState& p, long now_ms);
  // scene 模式下：负载 -> 封顶百分比（0~100，分段线性）
  int scene_pct(int load) const;

  AuxParams params_;
  std::vector<AuxPolicyState> states_;
  std::map<std::string, long> policy_tops_;
  bool suspended_ = false;
};

}  // namespace powerd
