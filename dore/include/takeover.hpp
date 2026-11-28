// 频率接管（LIMIT_MODE=scene）：引擎同时持有每簇 scaling_min_freq 与 scaling_max_freq
//
// 术语：这是用户所说的「动态调频」——Scene 的做法是 min 和 max 都归它，
// 调度窗口 [min, max] 完全由引擎决定；而 AUX（辅助调速器）只搬上限。
//
// 安全边界（来自 8E5 两个接力/限频模块的踩坑记录）：
//   1. min ≤ max 恒成立：内核 min > max 会 EINVAL，所以顺序永远是「先写 min 再写 max」；
//   2. powersave / userspace 调速器下 min 就是实际频率，写 min 等于钉死频率 → 一个字都不写；
//   3. 厂商（perfd / fpsgo）会把 min 抬起来做瞬时 boost。我们没有写过的 min（cur_min 不等于
//      自己上次写的值）一律不往下压，否则等于长期抵消 boost；
//   4. min 变化小于步进阈值、或距上次写入不足 dwell 时间时不写，避免每轮 ioctl 抖动。
#pragma once

#include <map>
#include <string>

namespace powerd {

struct TakeoverParams {
  bool enabled = false;
  // false = 只接管上限（用户最终确认的语义：min 完全不管，交给系统/厂商）
  bool write_min = false;
  long min_step_pct = 4;        // min 变化小于 hw_max 的该百分比就不写
  long min_dwell_ms = 3000;     // 同一簇两次 min 写入的最小间隔
  long min_pct = 0;             // 全局窗口下限百分比（0 = 只用 profile 的每簇下限）
  bool min_floor_only = false;  // true = 连自己写过的 min 也只抬不压（最保守）
};

struct TakeoverRequest {
  std::string policy;
  long target_max = 0;  // 本轮最终上限（已吸附到可用频点）
  long target_min = 0;  // 动态下限（AUX / 负载给的值，0 = 没有）
  long floor_min = 0;   // profile / 硬件下限（窗口底板）
  long hw_min = 0;
  long hw_max = 0;
  long cur_min = 0;     // 节点当前值（0 = 读不到）
  long cur_max = 0;
  bool critical = false;    // 主线程所在簇 → min = max = 目标（游戏态用）
  bool gov_unsafe = false;  // powersave / userspace
  long now_ms = 0;
};

struct TakeoverDecision {
  bool write_max = false;
  bool write_min = false;
  long max = 0;
  long min = 0;
  const char* reason = "";  // 静态字符串，仅供日志与单测
};

// 窗口整体上移（含 min 将高于当前 max）时先写 max 再写 min，避免 write_min_freq 被拒。
inline bool takeover_write_max_first(const TakeoverDecision& d, const TakeoverRequest& r) {
  return d.write_max && (d.max > r.cur_max || (d.write_min && d.min > r.cur_max));
}

class FreqTakeover {
 public:
  void configure(const TakeoverParams& p) { params_ = p; }
  const TakeoverParams& params() const { return params_; }
  bool enabled() const { return params_.enabled; }
  void set_enabled(bool v) { params_.enabled = v; }
  // 纯计算 + 内部 dwell / 步进状态；不碰任何设备节点
  TakeoverDecision decide(const TakeoverRequest& req);
  // 清空 dwell 与「自己写过谁」的记忆（退出接管 / 热重载 / 进游戏时调用）
  void reset() { last_.clear(); }
  long min_writes() const { return min_writes_; }
  long max_writes() const { return max_writes_; }
  // 上次自己写给该簇的 min（0 = 没写过）
  long own_min(const std::string& policy) const;

 private:
  struct Last {
    long min = 0;
    long ms = 0;
  };
  TakeoverParams params_;
  std::map<std::string, Last> last_;
  long min_writes_ = 0;
  long max_writes_ = 0;
};

}  // namespace powerd
