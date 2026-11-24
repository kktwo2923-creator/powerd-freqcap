#include "planner.hpp"
#include <algorithm>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include "logger.hpp"
namespace powerd {
namespace {
PolicyPlan build_plan(const std::string& n, long hw, long aux, long game, long scene, GameState s) {
  PolicyPlan p; p.policy=n; p.hardware_max=hw; p.hardware_min=0; p.aux_cap=aux; p.game_cap=game; p.scene_cap=scene;
  // 游戏态全周期（含进入瞬间与退出宽限）都按"接管态"处理：
  // 上限 = 硬件最高频，不再叠加日常/辅助/场景封顶。1.2.3 的语义就是进游戏先解锁。
  const bool in_game = s == GameState::kGameFas || s == GameState::kGameSystem ||
                       s == GameState::kGameEnter || s == GameState::kGameExitGrace;
  p.mode = s==GameState::kGameFas ? PolicyMode::kGameFas :
           in_game ? PolicyMode::kGameSystem :
           (scene > 0 ? PolicyMode::kScene : PolicyMode::kNormal);
  if (hw <= 0) return p;
  long cap=hw;
  if (s==GameState::kGameFas) { if (game>0) cap=std::min(cap,game); }
  else if (in_game) { /* 接管态：保持在硬件最高频 */ }
  else {
    if (aux>0) cap=std::min(cap,aux);
    if (scene>0) cap=std::min(cap,scene);
  }
  p.final_max=cap; p.has_write=cap>0; return p;
}
}
PolicyPlan make_policy_plan(const std::string& n,long hw,long aux,long game,long scene,GameState s){return build_plan(n,hw,aux,game,scene,s);}
PolicyPlan make_policy_plan(const std::string& n,long hw,long aux,long game,GameState s){return build_plan(n,hw,aux,game,0,s);}
bool UnifiedPlanner::plan(const std::vector<PolicyPlan>& in, std::vector<PolicyPlan>* out) {
  if (!out) return false;
  *out = in;
  bool any = false;
  for (auto& p : *out) {
    if (p.hardware_max <= 0) { p.final_max = 0; p.has_write = false; continue; }
    long cap = p.hardware_max;
    if (p.mode == PolicyMode::kGameFas) {
      if (p.game_cap > 0) cap = std::min(cap, p.game_cap);
    } else if (p.mode != PolicyMode::kGameSystem) {
      if (p.daily_cap > 0) cap = std::min(cap, p.daily_cap);
      if (p.aux_cap > 0) cap = std::min(cap, p.aux_cap);
      if (p.scene_cap > 0) cap = std::min(cap, p.scene_cap);
    }
    // 地板只取硬件最低频。早期版本在这里额外叠了 daily*20% / hw*50% 的"保险"，
    // 结果是用户把 CPU_PCT_* 配到 20% 以下会被静默抬回去 —— 配置形同虚设。
    const long floor = p.hardware_min > 0 ? p.hardware_min : 0;
    if (cap < floor) cap = floor;
    if (cap > p.hardware_max) cap = p.hardware_max;
    p.final_min = floor;
    p.final_max = cap;
    p.has_write = true;
    any = true;
  }
  return any;
}
std::vector<PolicyPlan> compute_daily_caps(const std::vector<CpuPolicy>& policies,
                                           const DailyCapParams& params) {
  std::vector<PolicyPlan> out;
  out.reserve(policies.size());
  if (policies.empty()) return out;

  // 与 v1.2.5 一致：按各 policy 硬件上限排序分档
  std::vector<long> hws;
  hws.reserve(policies.size());
  for (const auto& p : policies) hws.push_back(p.hardware_max);
  std::sort(hws.begin(), hws.end());
  hws.erase(std::unique(hws.begin(), hws.end()), hws.end());
  const size_t n = hws.size();

  for (const auto& p : policies) {
    PolicyPlan pp;
    pp.policy = p.name;
    pp.hardware_max = p.hardware_max;
    pp.hardware_min = p.hardware_min;
    if (p.hardware_max <= 0) { pp.has_write = false; out.push_back(pp); continue; }

    size_t tier = 0;
    for (size_t i = 0; i < n; ++i) { if (hws[i] == p.hardware_max) { tier = i; break; } }

    int pct;
    if (n > 1 && tier == n - 1) {
      pct = params.pct_big;
    } else if (tier == 0 && n > 1) {
      pct = params.pct_little;
    } else if (n >= 4 && tier == n - 2) {
      pct = params.pct_mid2;
    } else {
      pct = params.pct_mid;
    }
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;

    long cap = p.hardware_max * pct / 100;
    // 向下吸附到实际可用频点，避免写非法值被内核拒绝
    if (!p.freqs.empty() && cap > 0) {
      long snapped = 0;
      for (long f : p.freqs) {
        if (f <= cap) { snapped = f; break; }
      }
      if (snapped <= 0) snapped = p.freqs.back();
      cap = snapped;
    }
    pp.daily_cap = cap;
    pp.final_max = cap;
    pp.has_write = cap > 0;
    out.push_back(pp);
  }
  return out;
}

std::string scaling_max_freq_path(const std::string&p,const std::string&r){return r+"/"+p+"/scaling_max_freq";}
// 写 sysfs：直写失败（0444 / SELinux 只读）时 chmod 0644 重试，写完还原权限。
static bool write_node(const std::string& node, long v) {
  auto try_write = [&]() -> bool {
    std::ofstream f(node);
    if (!f) return false;
    f << v << '\n';
    f.flush();
    return static_cast<bool>(f);
  };
  if (try_write()) return true;
  struct stat st{};
  if (::stat(node.c_str(), &st) != 0) return false;
  const mode_t old = st.st_mode & 07777;
  if (::chmod(node.c_str(), 0644) != 0) return false;
  const bool ok = try_write();
  ::chmod(node.c_str(), old);
  return ok;
}

std::string scaling_min_freq_path(const std::string&p,const std::string&r){return r+"/"+p+"/scaling_min_freq";}
bool SysfsExecutor::write_max_freq(const std::string& p, long v, long cur) {
  if (v <= 0) { ++error_count_; return false; }
  if (cur > 0 && cur == v) { ++skip_count_; return true; }
  const std::string max_node = scaling_max_freq_path(p, cpufreq_root_);
  if (dry_run_) {
    ++write_count_;
    Logger::instance().info("dry-run: 写入 " + max_node + "=" + std::to_string(v));
    return true;
  }
  // 只设 scaling_max_freq：scaling_min_freq 一律不碰。
  // v1.3.3 曾经为了让 max 能写进去把 min 一起压下来，结果把下限也钉成了限频值
  // （用户看到"CPU min 也被改了"）。现在改成：下限高于目标就跳过本轮、只记一条日志，
  // 下限交给 perfd/厂商 boost 自己维护。
  const std::string min_node = scaling_min_freq_path(p, cpufreq_root_);
  const long cur_min = read_long_file(min_node, 0);
  if (cur_min > 0 && cur_min > v) {
    if (fail_logged_[p] != -v) {
      fail_logged_[p] = -v;
      Logger::instance().warn("目标上限 " + std::to_string(v) + " 低于内核当前下限 " +
                              std::to_string(cur_min) + "（" + p +
                              "），按「只设 max」策略跳过，不改 scaling_min_freq");
    }
    ++skip_count_;
    return false;
  }
  if (!write_node(max_node, v)) {
    ++error_count_;
    if (fail_logged_[p] != v) {
      fail_logged_[p] = v;
      Logger::instance().warn("写入失败 " + max_node + "=" + std::to_string(v));
    }
    return false;
  }
  fail_logged_.erase(p);
  ++write_count_;
  return true;
}
bool SysfsExecutor::write_min_freq(const std::string& p, long v, long cur) {
  if (v <= 0) { ++error_count_; return false; }
  if (cur > 0 && cur == v) { ++skip_count_; return true; }
  const std::string node = scaling_min_freq_path(p, cpufreq_root_);
  if (dry_run_) {
    ++write_count_;
    Logger::instance().info("dry-run: 写入 " + node + "=" + std::to_string(v));
    return true;
  }
  // 内核不接受 min > max，直接写会 EINVAL：先看当前 max
  const long cur_max = read_long_file(scaling_max_freq_path(p, cpufreq_root_), 0);
  if (cur_max > 0 && v > cur_max) {
    if (fail_logged_[p] != -v) {
      fail_logged_[p] = -v;
      Logger::instance().warn("下限目标 " + std::to_string(v) + " 高于当前上限 " +
                              std::to_string(cur_max) + "（" + p + "），跳过写 scaling_min_freq");
    }
    ++skip_count_;
    return false;
  }
  if (!write_node(node, v)) {
    ++error_count_;
    if (fail_logged_[p] != v) {
      fail_logged_[p] = v;
      Logger::instance().warn("写入失败 " + node + "=" + std::to_string(v));
    }
    return false;
  }
  ++write_count_;
  return true;
}

bool SysfsExecutor::write_min_if_higher(const std::string& p, long v) {
  if (v <= 0) { ++error_count_; return false; }
  const std::string node = scaling_min_freq_path(p, cpufreq_root_);
  const long cur = read_long_file(node, 0);
  if (cur > 0 && cur >= v) { ++skip_count_; return true; }   // 已经不低于目标：不动
  return write_min_freq(p, v, cur);
}

bool SysfsExecutor::restore_min_freq(const std::string& p, long hw_min) { return write_min_freq(p, hw_min, 0); }

bool SysfsExecutor::lock_min_max(const std::string& p, long v, long cur_min, long cur_max) {
  if (v <= 0) { ++error_count_; return false; }
  if (dry_run_) {
    ++write_count_;
    Logger::instance().info("dry-run: 锁定 " + p + " min=max=" + std::to_string(v));
    return true;
  }
  const std::string min_node = scaling_min_freq_path(p, cpufreq_root_);
  const long prev_min = cur_min > 0 ? cur_min : read_long_file(min_node, 0);
  bool lowered = false;
  if (prev_min > 0 && prev_min > v) {
    // 必须先降 min，否则 max 写不进去（内核 min ≤ max）
    if (!write_min_freq(p, v, prev_min)) return false;
    lowered = true;
  }
  const long cmax = cur_max > 0 ? cur_max : read_long_file(scaling_max_freq_path(p, cpufreq_root_), 0);
  if (!(cmax > 0 && cmax == v)) {
    if (!write_max_freq(p, v, cmax)) {
      if (lowered && prev_min > 0) write_min_freq(p, prev_min, 0);   // 回滚 min
      return false;
    }
  } else {
    ++skip_count_;
  }
  if (!lowered) {
    // 把 min 抬到目标频率（min = max = 目标）
    const long now_min = read_long_file(min_node, 0);
    if (!(now_min > 0 && now_min == v) && !write_min_freq(p, v, now_min)) {
      Logger::instance().warn("min 锁定失败（" + p + "）：max 已写到 " + std::to_string(v) +
                              "，min 仍是 " + std::to_string(now_min));
      return false;
    }
  }
  return true;
}

bool SysfsExecutor::restore_max_freq(const std::string& p, long v) {
  // 退出/停用的恢复路径必须比常规写更强：厂商 perfd 经常在运行期把
  // scaling_min_freq 抬到高位，此时 min > 目标 max，内核对 max 的写入会直接
  // EINVAL —— 常规 write_max_freq 会按「只设 max」策略跳过，结果是卸载/停止后
  // 上限仍停在限频值（用户看到的「卸载了还在限频」）。
  // 这里专用：直接写；失败且确认是 min 卡住时，先把 min 降回目标值（非
  // powersave/userspace，那两个 governor 下 min 就是实际频率），再写 max。
  if (v <= 0) {
    ++error_count_;
    return false;
  }
  const std::string max_node = scaling_max_freq_path(p, cpufreq_root_);
  const std::string min_node = scaling_min_freq_path(p, cpufreq_root_);
  if (dry_run_) {
    ++write_count_;
    Logger::instance().info("dry-run: 恢复 " + max_node + "=" + std::to_string(v));
    return true;
  }
  if (write_node(max_node, v)) {
    fail_logged_.erase(p);
    ++write_count_;
    return true;
  }
  const long cur_min = read_long_file(min_node, 0);
  const std::string gov = read_text_file(cpufreq_root_ + "/" + p + "/scaling_governor", "");
  if (cur_min > v && gov != "powersave" && gov != "userspace") {
    Logger::instance().warn("恢复上限 " + p + " 被较高的 min 挡住（min=" +
                            std::to_string(cur_min) + " > max=" + std::to_string(v) +
                            "），先把 min 降到目标值再写");
    if (write_node(min_node, v) && write_node(max_node, v)) {
      fail_logged_.erase(p);
      ++write_count_;
      return true;
    }
  }
  ++error_count_;
  if (fail_logged_[p] != v) {
    fail_logged_[p] = v;
    Logger::instance().warn("恢复上限失败 " + max_node + "=" + std::to_string(v) +
                            "（当前 min=" + std::to_string(cur_min) + "）");
  }
  return false;
}
}
