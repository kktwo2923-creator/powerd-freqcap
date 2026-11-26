#include "aux_controller.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "logger.hpp"

namespace powerd {

namespace {

// 最近邻吸附：AUX 的目标是"要跑到这个频率"，不是上限，
// 向下吸附会让小误差跨一整档（与 FAS 闭环同一处理）。
long snap_near(const std::vector<long>& freqs, long want) {
  if (freqs.empty()) return want;
  long best = freqs.front();
  long best_d = std::llabs(best - want);
  for (long f : freqs) {
    const long d = std::llabs(f - want);
    if (d < best_d) { best = f; best_d = d; }
  }
  return best;
}

}  // namespace

int AuxController::scene_pct(int load) const {
  if (load <= 0) return std::max(0, std::min(100, params_.pct_low));
  const int lo = std::max(0, std::min(100, params_.load_low));
  const int mi = std::max(lo, std::min(100, params_.load_mid));
  const int hi = std::max(mi, std::min(100, params_.load_high));
  const double pl = std::max(0, std::min(100, params_.pct_low));
  const double pm = std::max(0, std::min(100, params_.pct_mid));
  const double ph = std::max(0, std::min(100, params_.pct_high));
  double pct = ph;
  if (load <= lo) {
    pct = pl;
  } else if (load <= mi) {
    const double t = (mi > lo) ? static_cast<double>(load - lo) / (mi - lo) : 1.0;
    pct = pl + (pm - pl) * t;
  } else if (load <= hi) {
    const double t = (hi > mi) ? static_cast<double>(load - mi) / (hi - mi) : 1.0;
    pct = pm + (ph - pm) * t;
  }
  return static_cast<int>(std::lround(std::max(0.0, std::min(100.0, pct))));
}

void AuxController::apply_slew(AuxPolicyState& p, long now_ms) {
  if (p.freqs.empty()) return;
  const long goal = p.freqs[p.current_index];
  if (p.applied <= 0) {
    // 首轮直接到位，避免从 0 慢慢爬（会先写一个离谱的低频）
    p.applied = goal;
    p.last_slew_ms = now_ms;
  }
  long dt = now_ms - p.last_slew_ms;
  if (dt <= 0) dt = std::max(100, params_.sample_ms);
  if (dt > 5000) dt = 5000;   // 挂起/卡顿回来时别一步跳满
  p.last_slew_ms = now_ms;

  // ramp_*_mhz 是 MHz/s；换算成 kHz/ms 后正好等于同一个数字。
  // 0 = 不限速；旧实现 max(1L, 0*dt) 会变成 1kHz/ms（1MHz/s），从 1GHz 爬到
  // 2.8GHz 要半小时，用户设 0 的直觉完全相反。
  auto slew_limit = [](int mhz, long dt_ms) -> long {
    if (mhz <= 0) return std::numeric_limits<long>::max();
    return std::max(1L, static_cast<long>(mhz) * dt_ms);
  };
  const long up_limit = slew_limit(params_.ramp_up_mhz, dt);
  const long down_limit = slew_limit(params_.ramp_down_mhz, dt);
  long delta = goal - p.applied;
  const long lim = delta > 0 ? up_limit : down_limit;
  if (delta > lim) delta = lim;
  else if (delta < -lim) delta = -lim;
  p.applied += delta;

  const long applied = snap_near(p.freqs, p.applied);
  p.applied_max = applied;

  int ratio = p.cluster == 2 ? params_.min_ratio_prime
            : p.cluster == 0 ? params_.min_ratio_little : params_.min_ratio_mid;
  if (ratio <= 0) ratio = params_.min_ratio;
  if (ratio < 1) ratio = 1;
  if (ratio > 100) ratio = 100;
  long mn = applied * ratio / 100;
  const long hw_min = p.freqs.back();
  if (mn < hw_min) mn = hw_min;
  if (mn > applied) mn = applied;
  p.target_min = params_.dyn_min ? mn : 0;
}

void AuxController::init_policies(const std::vector<CpuPolicy>& policies) {
  states_.clear();
  // prime 簇 = 硬件最高频所在 policy（AUX_PRIME_BIAS 用它区分大核）
  long prime_max = 0, little_max = -1;
  for (const auto& p : policies) {
    if (p.hardware_max > prime_max) prime_max = p.hardware_max;
    if (little_max < 0 || p.hardware_max < little_max) little_max = p.hardware_max;
  }
  for (const auto& p : policies) {
    AuxPolicyState s;
    s.policy = p.name;
    s.freqs = p.freqs;
    s.cpus = p.cpus;
    s.is_prime = (prime_max > 0 && p.hardware_max == prime_max);
    s.cluster = s.is_prime ? 2 : (p.hardware_max == little_max ? 0 : 1);
    if (s.freqs.empty()) continue;

    // cap_index：日用封顶对应的档位（索引越小频率越高）
    // floor_index：允许降到的最低档位，按「封顶值 × AUX_FLOOR%」计算，
    // 与 v1.2.5 一致（floor 相对封顶值，而不是硬件最高频）。
    int n = static_cast<int>(s.freqs.size());
    long top = s.freqs.front();
    auto ti = policy_tops_.find(p.name);
    if (ti != policy_tops_.end() && ti->second > 0 && ti->second < top) top = ti->second;
    // 默认最低频：封顶低于该 policy 最低频点时，不能放开到 0（硬件最高）。
    s.cap_index = n - 1;
    for (int i = 0; i < n; ++i) {
      if (s.freqs[i] <= top) { s.cap_index = i; break; }
    }
    if (params_.floor_pct > 0) {
      long target = top * params_.floor_pct / 100;
      int idx = n - 1;
      for (int i = 0; i < n; ++i) {
        if (s.freqs[i] <= target) { idx = i; break; }
      }
      s.floor_index = std::min(idx, n - 1);
    } else {
      s.floor_index = n - 1;
    }
    if (s.floor_index < s.cap_index) s.floor_index = s.cap_index;
    // 初始档位 = 允许的最高档（日用封顶），不是 floor。
    // 设在 floor 会让「一启用辅助调速就立刻把 CPU 钉到最低频」，
    // 而 v1.2.5 也是从 cap_i 起步、靠负载逐步下探。
    s.current_index = s.cap_index;
    s.smooth_load = -1;   // -1 = 还没有有效采样（0% 负载也是有效值）
    s.last_change_ms = 0;
    s.applied_max = 0;
    s.applied = s.freqs[s.cap_index];
    s.last_slew_ms = 0;
    s.target_min = 0;
    states_.push_back(s);
  }
  Logger::instance().info("AUX 初始化 policy 数: " + std::to_string(states_.size()));
}

void AuxController::debug_set_policy(const std::string& name, const std::vector<long>& freqs,
                                     const std::vector<int>& cpus) {
  AuxPolicyState s;
  s.policy = name;
  s.freqs = freqs;
  s.cpus = cpus;
  s.cap_index = 0;
  s.floor_index = static_cast<int>(freqs.size()) - 1;
  s.current_index = s.floor_index;
  bool replaced = false;
  for (auto& st : states_) {
    if (st.policy == name) { st = s; replaced = true; break; }
  }
  if (!replaced) states_.push_back(s);
}

void AuxController::tick(const CpuUtilSampler& sampler, long now_ms, int temperature_c) {
  if (!params_.enabled || suspended_) return;

  // 温度保护：超过阈值时无视负载、无视最小驻留，逐档往下压
  const bool over_temp = params_.temp_c > 0 && temperature_c >= params_.temp_c;

  for (auto& p : states_) {
    // 超温走快通道：不采样、不驻留，直接降 step_down 档
    if (over_temp) {
      const int n_over = static_cast<int>(p.freqs.size());
      if (n_over <= 0) continue;
      const int old_over = p.current_index;
      p.current_index = std::min(p.current_index + std::max(1, params_.step_down), n_over - 1);
      // 索引越大频率越低：不能超过 floor_index
      p.current_index = std::min(p.current_index, p.floor_index);
      if (p.current_index != old_over) {
        p.last_change_ms = now_ms;
        Logger::instance().warn("AUX " + p.policy + " 超温降档 (" + std::to_string(temperature_c) +
                                "℃ >= " + std::to_string(params_.temp_c) + "℃) " +
                                std::to_string(old_over) + " -> " + std::to_string(p.current_index));
      }
      apply_slew(p, now_ms);
      continue;
    }

    CpuPolicy probe;
    probe.name = p.policy;
    probe.freqs = p.freqs;
    probe.cpus = p.cpus;
    const int load = sampler.policy_load(probe);
    if (load < 0) { apply_slew(p, now_ms); continue; }

    // 3:1 平滑：old*3 + new*1 over 4
    // 初值用 -1（init_policies 里设置）：load 真为 0 时也要走平滑，
    // 否则「降到 0% 后又回升」的第一轮会被当成首次采样直接跳变。
    if (p.smooth_load < 0) {
      p.smooth_load = load;
    } else {
      p.smooth_load = (p.smooth_load * params_.smooth_num + load * (params_.smooth_den - params_.smooth_num)) /
                       params_.smooth_den;
    }

    // 最小驻留：距上次换档不足则不动档位（但 applied 仍按速率限制滑向目标）
    if (now_ms - p.last_change_ms < params_.min_dwell_ms) { apply_slew(p, now_ms); continue; }

    if (params_.scene_mode) {
      // 对齐 Scene limiter：负载 -> 封顶百分比，连续映射（不跳档）
      const int pct = scene_pct(p.smooth_load);
      long cap = p.freqs.front();
      const auto ti = policy_tops_.find(p.policy);
      if (ti != policy_tops_.end() && ti->second > 0 && ti->second < cap) cap = ti->second;
      long goal_freq = cap * pct / 100;
      const long hw_min = p.freqs.back();
      if (goal_freq < hw_min) goal_freq = hw_min;
      // 吸附到频点并落到 [cap_index, floor_index]（不许越过日用封顶）
      int idx = 0;
      long best_d = -1;
      for (int i = 0; i < static_cast<int>(p.freqs.size()); ++i) {
        const long dd = std::llabs(p.freqs[i] - goal_freq);
        if (best_d < 0 || dd < best_d) { best_d = dd; idx = i; }
      }
      idx = std::max(idx, p.cap_index);
      idx = std::min(idx, p.floor_index);
      if (idx != p.current_index) {
        p.last_change_ms = now_ms;
        Logger::instance().info("AUX " + p.policy + " 目标 " +
                                std::to_string(p.freqs[idx]) + "kHz（负载 " +
                                std::to_string(p.smooth_load) + "% -> 封顶 " +
                                std::to_string(pct) + "%）");
        p.current_index = idx;
      }
      apply_slew(p, now_ms);
      continue;
    }

    // prime 簇升档阈值上浮：大核更难被抬起来（AUX_PRIME_BIAS）
    const int up_threshold = params_.up + (p.is_prime ? std::max(0, params_.prime_bias) : 0);
    // 降档滞回：负载要明显低于 down 才降（AUX_HYST）
    const int down_threshold = params_.down - std::max(0, params_.hyst);

    int old_index = p.current_index;
    if (p.smooth_load >= up_threshold) {
      int step = params_.step_up;
      if (p.smooth_load >= up_threshold + 10) step += 1;   // 远超阈值时翻倍
      p.current_index -= step;  // 索引越小频率越高
    } else if (p.smooth_load <= down_threshold) {
      p.current_index += params_.step_down;
    }

    const int n = static_cast<int>(p.freqs.size());
    if (n <= 0) continue;
    // 索引语义：越小频率越高。cap_index 是允许的最高档（索引上界不能小于它），
    // floor_index 是允许的最低档（索引不能超过它）。
    // 旧代码写成 max(·,floor) 再 min(·,cap)，两次钳制互相抵消，档位永远不动。
    p.current_index = std::max(0, std::min(p.current_index, n - 1));
    p.current_index = std::min(p.current_index, p.floor_index);   // 不低于 floor
    p.current_index = std::max(p.current_index, p.cap_index);     // 不高于 cap

    if (p.current_index != old_index) {
      p.last_change_ms = now_ms;
      Logger::instance().info("AUX " + p.policy + " 档位 " + std::to_string(old_index) + " -> " +
                              std::to_string(p.current_index) + " 负载 " +
                              std::to_string(p.smooth_load) + "% 目标频率 " +
                              std::to_string(p.freqs[p.current_index]) + "kHz");
    }
    apply_slew(p, now_ms);
  }
}

std::vector<PolicyPlanTarget> AuxController::targets() const {
  std::vector<PolicyPlanTarget> out;
  // AUX 关闭时不产出任何目标，否则 floor 档位会被 planner 当成上限，
  // 把 CPU 压到 floor（旧版 998400/1267200 卡顿即由此产生）。
  if (!params_.enabled) return out;
  out.reserve(states_.size());
  for (const auto& p : states_) {
    PolicyPlanTarget t;
    t.policy = p.policy;
    t.index = p.current_index;
    t.smooth_load = p.smooth_load;
    if (!p.freqs.empty() && p.current_index < static_cast<int>(p.freqs.size())) {
      t.target_max = p.freqs[p.current_index];
    }
    // P5：速率受限后的实际写入值 + 动态下限（未启用 dyn_min 时 target_min=0）
    if (p.applied_max > 0) t.target_max = p.applied_max;
    t.target_min = p.target_min;
    out.push_back(t);
  }
  return out;
}

void AuxController::reset_to_hardware_max() {
  for (auto& p : states_) {
    p.current_index = p.cap_index;
    p.smooth_load = -1;
    p.applied = 0;          // 下一轮直接按目标到位
    p.target_min = 0;
    p.last_slew_ms = 0;
  }
}

}  // namespace powerd
