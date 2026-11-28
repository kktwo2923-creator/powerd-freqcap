#include "takeover.hpp"

#include <cstdlib>

namespace powerd {
namespace {
long clamp_long(long v, long lo, long hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}
}  // namespace

long FreqTakeover::own_min(const std::string& policy) const {
  const auto it = last_.find(policy);
  return it == last_.end() ? 0 : it->second.min;
}

TakeoverDecision FreqTakeover::decide(const TakeoverRequest& r) {
  TakeoverDecision d;
  if (!params_.enabled) {
    d.reason = "disabled";
    return d;
  }
  if (r.target_max <= 0) {
    d.reason = "no-target";
    return d;
  }
  const long hw_min = r.hw_min > 0 ? r.hw_min : 1;
  const long hw_max = r.hw_max > hw_min ? r.hw_max : r.target_max;
  const long max = clamp_long(r.target_max, hw_min, hw_max);
  d.max = max;
  d.write_max = !(r.cur_max > 0 && r.cur_max == max);
  // 只压上限模式：min 一个字都不写（连读都不影响决策）
  if (!params_.write_min) {
    d.min = 0;
    d.write_min = false;
    d.reason = d.write_max ? "max-only" : "hold";
    if (d.write_max) ++max_writes_;
    return d;
  }

  // 窗口底板：profile 下限 / AUX 动态下限 / 全局下限百分比，三者取大
  long want = r.target_min;
  if (r.floor_min > want) want = r.floor_min;
  if (params_.min_pct > 0) {
    const long v = hw_max * clamp_long(params_.min_pct, 1, 100) / 100;
    if (v > want) want = v;
  }
  want = clamp_long(want, hw_min, max);

  // 关键簇：min = max = 目标（钉住主线程所在簇，避免掉档抖动）
  if (r.critical) {
    d.min = max;
    if (r.gov_unsafe) {
      d.write_min = false;
      d.reason = d.write_max ? "max-only(gov)" : "gov-unsafe";
      if (d.write_max) ++max_writes_;
      return d;
    }
    d.write_min = !(r.cur_min > 0 && r.cur_min == max);
    auto& st = last_[r.policy];
    if (d.write_min) {
      st.min = max;
      st.ms = r.now_ms;
      ++min_writes_;
    }
    if (d.write_max) ++max_writes_;
    d.reason = d.write_min ? "critical-lock" : (d.write_max ? "max-only" : "hold");
    return d;
  }

  d.min = want;
  if (r.gov_unsafe) {
    // powersave / userspace：min 就是实际频率，写它等于钉死频率（8E5 v1.2.0 事故）
    d.write_min = false;
    d.reason = d.write_max ? "max-only(gov)" : "gov-unsafe";
    if (d.write_max) ++max_writes_;
    return d;
  }

  const auto it = last_.find(r.policy);
  const long own = it == last_.end() ? 0 : it->second.min;

  if (r.cur_min > 0 && r.cur_min == want) {
    d.write_min = false;
    d.reason = d.write_max ? "max-only" : "hold";
    if (d.write_max) ++max_writes_;
    return d;
  }
  // 往下压只压自己写过的值：cur_min 不等于我们写过的值，说明是厂商 boost，
  // 压下去等于长期抵消 perfd，反而掉帧。
  const bool ours = own > 0 && r.cur_min > 0 && r.cur_min == own;
  if (want < r.cur_min && !ours) {
    d.write_min = false;
    d.reason = d.write_max ? "max-only(vendor-min)" : "vendor-min";
    if (d.write_max) ++max_writes_;
    return d;
  }
  if (params_.min_floor_only && r.cur_min > 0 && r.cur_min >= want) {
    d.write_min = false;
    d.reason = d.write_max ? "max-only(floor-only)" : "floor-only";
    if (d.write_max) ++max_writes_;
    return d;
  }
  const long step = hw_max * clamp_long(params_.min_step_pct, 0, 50) / 100;
  if (step > 0 && r.cur_min > 0 && std::labs(want - r.cur_min) < step) {
    d.write_min = false;
    d.reason = d.write_max ? "max-only(step)" : "step";
    if (d.write_max) ++max_writes_;
    return d;
  }
  if (params_.min_dwell_ms > 0 && it != last_.end() && it->second.ms > 0 && r.now_ms > 0 &&
      r.now_ms - it->second.ms < params_.min_dwell_ms) {
    d.write_min = false;
    d.reason = d.write_max ? "max-only(dwell)" : "dwell";
    if (d.write_max) ++max_writes_;
    return d;
  }
  d.write_min = true;
  auto& st = last_[r.policy];
  st.min = want;
  st.ms = r.now_ms;
  ++min_writes_;
  if (d.write_max) ++max_writes_;
  d.reason = d.write_max ? "min+max" : "min";
  return d;
}

}  // namespace powerd
