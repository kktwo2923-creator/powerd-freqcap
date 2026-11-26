#include "scene_like_controller.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

#include "logger.hpp"

namespace powerd {

namespace {

int freq_index_for_pct(const std::vector<long>& freqs, long hw_max, int pct) {
  if (freqs.empty() || hw_max <= 0) return 0;
  long target = hw_max * pct / 100;
  for (size_t i = 0; i < freqs.size(); ++i) {
    if (freqs[i] <= target) return static_cast<int>(i);
  }
  return static_cast<int>(freqs.size()) - 1;
}

// 最近频点吸附（FAS 闭环专用）。闭环目标是"目标频率"而不是"上限"：
//   * 向下吸附（SceneLimiter::snap 的做法）会让任意小的负控制量都跨一整档，
//     在 vsync 锁 60 的游戏里表现为"每秒掉一档、掉到底再跳回顶上"；
//   * 最近邻等价于内核 CPUFREQ_RELATION_L 把 scaling_max_freq 落到可用频点，
//     即 fas-rs 直接写原始频率的行为，摆动被限制在 ±半档。
int snap_index_near(const std::vector<long>& freqs, long want) {
  if (freqs.empty()) return 0;
  int best = 0;
  long best_d = std::llabs(freqs.front() - want);
  for (size_t i = 1; i < freqs.size(); ++i) {
    const long dcur = std::llabs(freqs[i] - want);
    if (dcur < best_d) {   // 平局取更高频点（索引更小），宁可多给一点
      best = static_cast<int>(i);
      best_d = dcur;
    }
  }
  return best;
}

// 统一档位钳制：索引越小频率越高。cap 是允许的最高频（上界），floor 是最低频（下界）。
// 必须先 min(floor) 再 max(cap)，否则 floor_index < cap_index（FAS_FLOOR 大于
// CPU_PCT_* 时会出现）会把结果抬到 cap 之上，违反日用封顶。
int clamp_index(int idx, int n, int cap, int floor) {
  if (n <= 0) return 0;
  if (idx < 0) idx = 0;
  if (idx >= n) idx = n - 1;
  if (floor < cap) floor = cap;
  return std::max(std::min(idx, floor), cap);
}

std::string fmt1(double v) {
  std::ostringstream os;
  os << std::fixed << std::setprecision(1) << v;
  return os.str();
}

std::string fmt2(double v) {
  std::ostringstream os;
  os << std::fixed << std::setprecision(2) << v;
  return os.str();
}

// 逗号/空格/分号分隔的浮点列表 → 升序去重（目标帧率档位）
std::vector<double> parse_double_list(const std::string& text) {
  std::vector<double> out;
  std::string cur;
  auto flush = [&]() {
    if (cur.empty()) return;
    try {
      size_t idx = 0;
      const double v = std::stod(cur, &idx);
      if (idx > 0 && v > 0.0) out.push_back(v);
    } catch (...) {
      // 非法片段直接忽略
    }
    cur.clear();
  };
  for (char c : text) {
    if (c == ',' || c == ' ' || c == ';' || c == '|' || c == '\t' || c == '\n') flush();
    else cur.push_back(c);
  }
  flush();
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

}  // namespace

void SceneLikeController::init_policies(const std::vector<CpuPolicy>& policies) {
  states_.clear();
  for (const auto& p : policies) {
    if (p.freqs.empty()) continue;
    SceneLikeState s;
    s.policy = p.name;
    s.freqs = p.freqs;
    s.cpus = p.cpus;
    const int n = static_cast<int>(s.freqs.size());
    // 日用封顶（CPU_PCT_*）：cap_index 取"不超过封顶值的最高频点"，
    // 闭环再怎么要频也不会越过配置的百分比。
    // 默认 n-1（最低频）：封顶低于该 policy 最低频点时，不能放开到 0（硬件最高）。
    s.cap_index = n - 1;
    {
      long top = s.freqs.front();
      const auto ti = policy_tops_.find(s.policy);
      if (ti != policy_tops_.end() && ti->second > 0 && ti->second < top) top = ti->second;
      for (int i = 0; i < n; ++i) {
        if (s.freqs[i] <= top) { s.cap_index = i; break; }
      }
    }
    if (params_.floor_pct > 0) {
      long hw = s.freqs.front();
      s.floor_index = freq_index_for_pct(s.freqs, hw, params_.floor_pct);
      s.floor_index = std::min(s.floor_index, n - 1);
    } else {
      s.floor_index = n - 1;
    }
    // floor 不得高于 cap：FAS_FLOOR 大于 CPU_PCT_* 时，floor_index 会落在 cap 左边。
    if (s.floor_index < s.cap_index) s.floor_index = s.cap_index;
    // 性能控制器默认从最高档开始，避免无 FPS 数据时首轮误落到 floor（约 20%）。
    s.current_index = s.cap_index;
    s.smooth_load = 0.0;
    s.smooth_fps = 0.0;
    s.frame_error = 0.0;
    s.last_change_ms = 0;
    s.applied_max = 0;
    s.forced_down = false;
    s.want_freq = s.freqs[s.current_index];
    s.cur_freq = s.want_freq;
    s.fas_freq = s.want_freq;
    states_.push_back(s);
  }
  Logger::instance().info("SceneLike 初始化 policy 数: " + std::to_string(states_.size()) +
                          " source=" + (params_.source == ControlSource::kFas ? "fas" : "aux") +
                          (params_.fas_law() ? " law=frametime" : " law=step"));
}

void SceneLikeController::debug_set_policy(const std::string& name,
                                           const std::vector<long>& freqs,
                                           const std::vector<int>& cpus) {
  if (freqs.empty()) return;
  SceneLikeState s;
  s.policy = name;
  s.freqs = freqs;
  s.cpus = cpus;
  s.cap_index = static_cast<int>(freqs.size()) - 1;
  {
    const auto ti = policy_tops_.find(name);
    const long top = (ti != policy_tops_.end() && ti->second > 0 && ti->second < freqs.front())
                         ? ti->second
                         : freqs.front();
    for (size_t i = 0; i < freqs.size(); ++i) {
      if (freqs[i] <= top) { s.cap_index = static_cast<int>(i); break; }
    }
  }
  s.floor_index = static_cast<int>(freqs.size()) - 1;
  if (s.floor_index < s.cap_index) s.floor_index = s.cap_index;
  // 性能控制器默认从最高档开始，避免无 FPS 数据时首轮误落到 floor（约 20%）。
  s.current_index = s.cap_index;
  s.want_freq = freqs[s.current_index];
  s.cur_freq = s.want_freq;
  s.fas_freq = s.want_freq;
  bool replaced = false;
  for (auto& st : states_) {
    if (st.policy == name) { st = s; replaced = true; break; }
  }
  if (!replaced) states_.push_back(s);
}

int SceneLikeController::sample_ms() const {
  if (!params_.fas_law()) return params_.sample_ms > 0 ? params_.sample_ms : 2000;
  const int ctrl = params_.ctrl_interval_ms > 0 ? params_.ctrl_interval_ms : 1000;
  if (params_.sample_ms <= 0) return ctrl;
  return std::min(params_.sample_ms, ctrl);
}

double SceneLikeController::pick_target_fps(double fps) const {
  const std::vector<double>& lv = params_.target_levels;
  if (lv.empty()) return params_.target_fps;
  // fas-rs Buffer::target_fps：fps < max(first-10, 10) → 无目标（P0 档位也不可信）
  const double floor_fps = std::max(lv.front() - 10.0, 10.0);
  if (fps <= 0.0 || fps < floor_fps) return 0.0;
  for (double t : lv) {
    if (fps <= t + 3.0) return t;
  }
  return lv.back();
}

void SceneLikeController::update_offsets(SceneLikeState& st, double util, long now_ms,
                                         double temperature) {
  if (st.offset_ms <= 0) {
    // 首次建立基准：不立刻动偏移，避免刚进游戏就白扣 0.1 fps
    st.offset_ms = now_ms;
    st.util = util;
    return;
  }
  const long dt = now_ms - st.offset_ms;
  if (dt <= 0 || dt < params_.offset_update_ms) {
    st.util = util;
    return;
  }
  st.offset_ms = now_ms;
  const double step = params_.temp_step * (static_cast<double>(dt) / 1000.0);
  const double temp_min = params_.temp_offset_min < 0.0 ? params_.temp_offset_min : -1e9;

  // 温控：超阈值 −step，否则 +step（fas-rs Thermal::target_fps_offset）
  if (params_.temp_c > 0 && temperature >= static_cast<double>(params_.temp_c)) {
    st.thermal_offset -= step;
  } else {
    st.thermal_offset += step;
  }
  st.thermal_offset = std::clamp(st.thermal_offset, temp_min, 0.0);

  // util 反馈：≤low 归零、≤mid −step、≥high +step，clamp [util_offset_min, 0]
  if (util >= 0.0) {
    const double util_min = params_.util_offset_min < 0.0 ? params_.util_offset_min : -1e9;
    if (util <= params_.util_low) st.util_offset = 0.0;
    else if (util <= params_.util_mid) st.util_offset -= step;
    else if (util >= params_.util_high) st.util_offset += step;
    st.util_offset = std::clamp(st.util_offset, util_min, 0.0);
  }

  st.util = util;
  st.target_offset = st.thermal_offset + st.util_offset;
}

int SceneLikeController::decide_index(SceneLikeState& st, double load, double util,
                                      double fps, long now_ms, double temperature,
                                      long cur_top) {
  (void)load;  // 帧时间闭环不用簇负载；保留参数是为了和步进路径共用签名
  const int n = static_cast<int>(st.freqs.size());
  if (n <= 0) return 0;

  // 闭环重算节流（FAS_CTRL_INTERVAL_MS；0 = 每 tick 都算，与 fas-rs 每帧一致）
  if (params_.ctrl_interval_ms > 0 && st.control_ms > 0 &&
      now_ms - st.control_ms < params_.ctrl_interval_ms) {
    int idx = snap_index_near(st.freqs, st.want_freq);
    return clamp_index(idx, n, st.cap_index, st.floor_index);
  }
  st.control_ms = now_ms;

  const double target = pick_target_fps(fps);
  st.target_fps_now = target;
  if (target <= 0.0) {
    // 目标帧率不可信（低于最低档 10fps 以上）：本轮不动作，保持当前档位
    st.want_freq = st.freqs[st.current_index];
    st.control_khz = 0;
    st.jank = true;
    return st.current_index;
  }

  // ── 观测：帧时间 ────────────────────────────────────────────────────────
  // fps 是 fas-rs 输出的一帧平均帧率。没有 fps 就没有误差信号 —— 本轮不动档位，
  // 否则"无观测"会被算成"刚好达标"而持续小幅降频。
  if (fps <= 0.0) {
    st.jank = true;
    st.control_khz = 0;
    st.frame_ms = 0.0;
    st.want_freq = st.freqs[st.current_index];
    return st.current_index;
  }
  st.prev_fps = fps;
  st.last_fps_ms = now_ms >= 1 ? now_ms : 1;

  double frame_ms = 1000.0 / fps;
  bool stalled = false;
  // 只有拿到帧戳（fas-rs 的 last_frame_ms）才能分辨"没有新帧"：超过 FAS_JANK_MS
  // 没新帧时按 fas-rs 的 additional_frametime 语义，把这段停帧时长当成一次长帧。
  // 没有帧戳时不能用"fps 值没变化"当卡顿 —— fas-rs 的 fps 常常稳定在 59.7 不动。
  if (st.frame_stamp >= 0 && st.last_frame_ms > 0 &&
      now_ms - st.last_frame_ms > params_.jank_ms) {
    frame_ms = static_cast<double>(now_ms - st.last_frame_ms);
    stalled = true;
  }
  st.frame_ms = frame_ms;

  // ── jank 判定（fas-rs: current_fps_long < target − 2）────────────────────
  st.jank = stalled || (fps < target - params_.jank_fps_tol);

  // ── 温控 / util 偏移 ───────────────────────────────────────────────────
  update_offsets(st, util, now_ms, temperature);
  st.forced_down = params_.temp_c > 0 && temperature >= static_cast<double>(params_.temp_c);

  // ── 控制律 ─────────────────────────────────────────────────────────────
  // margin：FAS_MARGIN_BASE>0 时按 target/60 缩放（Scene 四档 3/1/0/0），否则用 FAS_MARGIN_FPS
  const double margin = params_.margin_base > 0.0
                            ? params_.margin_base * target / 60.0
                            : std::max(0.0, params_.margin_fps);
  const double target_thermal = std::clamp(target + st.thermal_offset, 0.0, target);
  const double adjusted = target_thermal + st.util_offset - margin;

  long control = 0;
  if (adjusted > 0.0) {
    // control(kHz) = (frame_ms × adjusted − 1000) × kp，kp 以 1e-6·kHz/单位误差计
    //   kp=0.0003 → 300 kHz / (ms·fps) 误差，等价 fas-rs 的 (nanos − 1s) × kp。
    control = static_cast<long>(
        std::llround((frame_ms * adjusted - 1000.0) * params_.kp * 1e6));
  }
  st.control_khz = control;

  // 积分基点是控制器自己的目标（fas-rs 的 cur_fas_freq），不是吸附后的档位频率：
  // 档位吸附会把"没跨过下一档"的控制量吃掉，低频段的小误差就永远推不上去。
  const long lo = st.freqs.back();
  const long hi = st.freqs.front();
  long base = st.fas_freq > 0 ? st.fas_freq : st.freqs[st.current_index];
  long want = std::clamp(base + control, lo, hi);

  // util 门限：非 jank 且有 util 时 want = min(want, cur_max × util / util_ref)
  // cur_max 取"所有簇里最高的实测频率"（fas-rs 的 cur_freq_max）：如果按每簇自己的
  // 实测频率反推，小簇空闲时会被压得更低 → 频率降 → 门限再降，形成棘轮死锁。
  if (!st.jank && util >= 0.0 && params_.util_gate && params_.util_ref > 0.0) {
    const long cur = cur_top > 0 ? cur_top : base;
    const long sugg = static_cast<long>(static_cast<double>(cur) * util / params_.util_ref);
    if (sugg > 0) want = std::min(want, sugg);
  }
  st.fas_freq = want;
  st.want_freq = want;

  int idx = snap_index_near(st.freqs, want);
  // 先压 floor 再抬 cap：cap 必须在最后生效（floor < cap 时也不能越过日用封顶）。
  return clamp_index(idx, n, st.cap_index, st.floor_index);
}

void SceneLikeController::tick(const CpuUtilSampler& sampler, long now_ms, double fps,
                               double temperature, double util, long frame_stamp) {
  if (!params_.enabled || suspended_) return;
  if (fps > 0) last_fps_ = fps;

  // 实测频率（util 门限的基准）：一次算全，门限要用全局最高簇（fas-rs cur_freq_max）
  long cur_top = 0;
  for (auto& p : states_) {
    const auto cf = cur_freqs_.find(p.policy);
    if (cf != cur_freqs_.end() && cf->second > 0) {
      p.cur_freq = cf->second;
    } else if (!p.freqs.empty()) {
      p.cur_freq = p.freqs[std::min(p.current_index, static_cast<int>(p.freqs.size()) - 1)];
    } else {
      p.cur_freq = 0;
    }
    cur_top = std::max(cur_top, p.cur_freq);
  }

  for (auto& p : states_) {
    CpuPolicy probe;
    probe.name = p.policy;
    probe.freqs = p.freqs;
    probe.cpus = p.cpus;
    const int load = sampler.policy_load(probe);

    // 3:1 平滑（负载与 FPS 各自平滑）
    if (load >= 0) {
      if (p.smooth_load <= 0.0) p.smooth_load = load;
      else p.smooth_load = (p.smooth_load * params_.smooth_num +
                            load * (params_.smooth_den - params_.smooth_num)) /
                           params_.smooth_den;
    }
    if (last_fps_ > 0) {
      if (p.smooth_fps <= 0.0) p.smooth_fps = last_fps_;
      else p.smooth_fps = (p.smooth_fps * params_.smooth_num +
                           last_fps_ * (params_.smooth_den - params_.smooth_num)) /
                          params_.smooth_den;
    }

    if (p.freqs.empty()) continue;
    const int n = static_cast<int>(p.freqs.size());

    // ── 帧时间闭环路径（FAS + 配了目标帧率）──────────────────────────────
    if (params_.fas_law()) {
      if (frame_stamp >= 0) {
        // 有新帧就刷新基准；首轮先把基准建在当下，避免刚进游戏就判成 jank
        if (p.frame_stamp < 0 || frame_stamp != p.frame_stamp) p.last_frame_ms = now_ms;
        p.frame_stamp = frame_stamp;
      }
      p.decided_index = decide_index(p, static_cast<double>(load), util, last_fps_,
                                     now_ms, temperature, cur_top);
      p.frame_error = 0.0;
      continue;
    }

    // ── 老路径：步进（AUX / FAS 未配目标帧率）────────────────────────────
    p.want_freq = p.freqs[std::min(p.current_index, n - 1)];

    // 最小驻留：距上次换档不足则不动
    if (now_ms - p.last_change_ms < params_.min_dwell_ms) continue;

    const int old_index = p.current_index;
    int step = 0;
    p.forced_down = false;

    // 温度强制降档（优先级最高）
    if (params_.temp_c > 0 && temperature >= params_.temp_c) {
      step = params_.step_down;
      p.forced_down = true;
      p.frame_error = 0.0;
    } else if (params_.source == ControlSource::kFas && params_.target_fps > 0 &&
               p.smooth_fps > 0) {
      // FAS 老行为：把帧误差映射为升降档决策（仅当显式关闭闭环时才会走到这里）
      const double err = params_.target_fps - p.smooth_fps;  // >0 表示掉帧，需要升档
      p.frame_error = err;
      const double margin = params_.margin_fps > 0 ? params_.margin_fps : 1.0;
      if (err > margin) {
        step = -params_.step_up;
        if (params_.hyst > 0 && err > margin + params_.hyst) step -= params_.step_up;
      } else if (err < -margin) {
        step = params_.step_down;
        if (params_.hyst > 0 && err < -(margin + params_.hyst)) step += params_.step_down;
      }
    } else {
      // 负载阈值模式（AUX，或 FAS 未配置目标 FPS）
      p.frame_error = 0.0;
      if (p.smooth_load >= params_.up) {
        step = -params_.step_up;
        if (params_.hyst > 0 && p.smooth_load >= params_.up + params_.hyst) step -= params_.step_up;
      } else if (p.smooth_load <= params_.down) {
        step = params_.step_down;
      }
    }

    if (step == 0) continue;

    // prime bias：大核（最高档索引 0 侧）优先降档 / 小核优先升档
    if (params_.prime_bias) {
      // current_index == 0 附近视为大核高档位；降档时额外多降 1 档（更快让出大核）
      if (step > 0 && p.current_index <= 1) step += 1;
    }

    p.current_index = clamp_index(p.current_index + step, n, p.cap_index, p.floor_index);

    if (p.current_index != old_index) {
      p.last_change_ms = now_ms;
      Logger::instance().info("SceneLike " + p.policy + " 档位 " + std::to_string(old_index) +
                              " -> " + std::to_string(p.current_index) + " 负载 " +
                              std::to_string(static_cast<int>(p.smooth_load)) + "% fps " +
                              std::to_string(static_cast<int>(p.smooth_fps)) + " err " +
                              std::to_string(static_cast<int>(p.frame_error)) + " 目标频率 " +
                              std::to_string(p.freqs[p.current_index]) + "kHz");
    }
    p.want_freq = p.freqs[p.current_index];
  }

  if (!params_.fas_law()) return;

  // ── 簇间防倒挂：无 extra policy 时各簇限制在 max ±spread（fas-rs 默认 ±100MHz）──
  long top = 0;
  for (const auto& p : states_) {
    if (!p.freqs.empty()) top = std::max(top, p.want_freq);
  }
  if (top > 0 && params_.cluster_spread_mhz > 0) {
    const long spread = static_cast<long>(params_.cluster_spread_mhz) * 1000L;
    for (auto& p : states_) {
      if (p.freqs.empty()) continue;
      p.want_freq = std::clamp(p.want_freq, top - spread, top + spread);
      p.fas_freq = p.want_freq;   // 积分目标跟随簇间约束，避免下一轮又顶回去
    }
  }

  // ── 吸附 + 换档 + 日志 ─────────────────────────────────────────────────
  for (auto& p : states_) {
    if (p.freqs.empty()) continue;
    const int n = static_cast<int>(p.freqs.size());
    int idx = clamp_index(snap_index_near(p.freqs, p.want_freq), n, p.cap_index,
                          p.floor_index);
    if (idx == p.current_index) continue;
    const int old = p.current_index;
    p.current_index = idx;
    p.last_change_ms = now_ms;
    Logger::instance().info(
        "FAS " + p.policy + " " + std::to_string(old) + " -> " + std::to_string(idx) +
        " frame=" + fmt1(p.frame_ms) + "ms off=" + fmt2(p.target_offset) + " control=" +
        std::to_string(p.control_khz) + "kHz tgt=" + fmt1(p.target_fps_now) +
        (p.jank ? " jank" : "") + (p.util >= 0.0 ? " util=" + fmt2(p.util) : " util=?"));
  }
}

std::vector<SceneLikeTarget> SceneLikeController::targets() const {
  std::vector<SceneLikeTarget> out;
  out.reserve(states_.size());
  for (const auto& p : states_) {
    SceneLikeTarget t;
    t.policy = p.policy;
    t.index = p.current_index;
    t.smooth_load = p.smooth_load;
    t.smooth_fps = p.smooth_fps;
    t.frame_error = p.frame_error;
    t.forced_down = p.forced_down;
    if (!p.freqs.empty() && p.current_index < static_cast<int>(p.freqs.size())) {
      t.target_max = p.freqs[p.current_index];
    }
    out.push_back(t);
  }
  return out;
}

void SceneLikeController::reset_to_hardware_max() {
  for (auto& p : states_) {
    p.current_index = p.cap_index;
    p.smooth_load = 0.0;
    p.smooth_fps = 0.0;
    p.frame_error = 0.0;
    p.forced_down = false;
    p.thermal_offset = 0.0;
    p.util_offset = 0.0;
    p.target_offset = 0.0;
    p.offset_ms = 0;
    p.control_ms = 0;
    p.jank = false;
    p.util = -1.0;
    p.control_khz = 0;
    p.frame_ms = 0.0;
    p.target_fps_now = 0.0;
    p.last_frame_ms = 0;
    p.last_fps_ms = 0;
    p.prev_fps = -1.0;
    p.frame_stamp = -1;
    p.want_freq = p.freqs.empty() ? 0 : p.freqs[p.current_index];
    p.fas_freq = p.want_freq;
    p.cur_freq = 0;
  }
}

SceneLikeParams build_aux_params(const ConfigLike& cfg) {
  SceneLikeParams p;
  p.source = ControlSource::kAux;
  p.enabled = cfg.get_bool("AUX_ENABLED", true);
  p.up = static_cast<int>(cfg.get_long("AUX_UP", 70));
  p.down = static_cast<int>(cfg.get_long("AUX_DOWN", 40));
  p.floor_pct = static_cast<int>(cfg.get_long("AUX_FLOOR", 30));
  p.step_up = static_cast<int>(cfg.get_long("AUX_STEP_UP", 1));
  p.step_down = static_cast<int>(cfg.get_long("AUX_STEP_DOWN", 1));
  p.hyst = static_cast<int>(cfg.get_long("AUX_HYST", 10));
  p.target_fps = 0.0;
  p.margin_fps = 0.0;
  // AUX_PRIME_BIAS 是 0..20 的整数阈值上浮量，不是布尔；用 get_bool 解析会把
  // 出厂值 "5" 判成 false（get_bool 对非 true/1 的值一律返回 def）。
  p.prime_bias = cfg.get_long("AUX_PRIME_BIAS", 5) != 0;
  p.temp_c = static_cast<int>(cfg.get_long("AUX_TEMP_C", 0));
  p.sample_ms = static_cast<int>(cfg.get_long("AUX_SAMPLE_MS",
                                              cfg.get_long("AUX_SAMPLE_SEC", 2) * 1000));
  p.min_dwell_ms = static_cast<int>(cfg.get_long("AUX_MIN_DWELL_SEC",
                                                 cfg.get_long("AUX_MIN_DWELL", 4))) * 1000;
  p.smooth_num = 3;
  p.smooth_den = 4;
  return p;
}

SceneLikeParams build_fas_params(const ConfigLike& cfg) {
  SceneLikeParams p;
  p.source = ControlSource::kFas;
  p.enabled = cfg.get_bool("FAS_CONTROL_ENABLED", false);

  // 目标帧率：FAS_TARGET_FPS 支持单值或逗号数组（N1 的 FAS-TARGET-FPS-LEVELS）；
  // FAS_TARGET_FPS_LEVELS 显式覆盖（升序给出多档）
  std::vector<double> levels = parse_double_list(cfg.get_str("FAS_TARGET_FPS_LEVELS", ""));
  if (levels.empty()) levels = parse_double_list(cfg.get_str("FAS_TARGET_FPS", ""));
  if (levels.size() >= 2) {
    p.target_levels = levels;
    p.target_fps = 0.0;
  } else if (levels.size() == 1) {
    p.target_fps = levels.front();
  } else {
    // ConfigLike 的实现没有 get_str 时退回数值读取（单档）
    p.target_fps = cfg.get_double("FAS_TARGET_FPS", 0.0);
  }
  p.margin_fps = cfg.get_double("FAS_MARGIN_FPS", 0.0);
  p.temp_c = static_cast<int>(cfg.get_long("FAS_TEMP_C", 0));

  // 帧时间闭环参数（P0）
  p.kp = cfg.get_double("FAS_KP", 0.0003);
  if (p.kp <= 0.0) p.kp = 0.0003;
  p.margin_base = cfg.get_double("FAS_MARGIN_BASE", 0.0);
  p.util_low = cfg.get_double("FAS_UTIL_LOW", 0.10);
  p.util_mid = cfg.get_double("FAS_UTIL_MID", 0.55);
  p.util_high = cfg.get_double("FAS_UTIL_HIGH", 0.65);
  p.util_gate = cfg.get_bool("FAS_UTIL_GATE", true);
  p.util_ref = cfg.get_double("FAS_UTIL_REF", 0.5);
  if (p.util_ref <= 0.0) p.util_ref = 0.5;
  p.temp_step = cfg.get_double("FAS_TEMP_STEP", 0.1);
  if (p.temp_step <= 0.0) p.temp_step = 0.1;
  p.temp_offset_min = cfg.get_double("FAS_TEMP_OFFSET_MIN", -3.0);
  p.util_offset_min = cfg.get_double("FAS_UTIL_OFFSET_MIN", -3.0);
  p.offset_update_ms = static_cast<int>(cfg.get_long("FAS_OFFSET_UPDATE_MS", 1000));
  if (p.offset_update_ms <= 0) p.offset_update_ms = 1000;
  p.jank_ms = static_cast<int>(cfg.get_long("FAS_JANK_MS", 1000));
  p.jank_fps_tol = cfg.get_double("FAS_JANK_FPS_TOL", 2.0);
  p.idle_fps = cfg.get_double("FAS_IDLE_FPS", 0.0);
  p.ctrl_interval_ms = static_cast<int>(cfg.get_long("FAS_CTRL_INTERVAL_MS", 0));
  p.cluster_spread_mhz = static_cast<int>(cfg.get_long("FAS_CLUSTER_SPREAD_MHZ", 100));

  // 新增可选键
  p.step_up = static_cast<int>(cfg.get_long("FAS_STEP_UP", 1));
  p.step_down = static_cast<int>(cfg.get_long("FAS_STEP_DOWN", 1));
  p.hyst = static_cast<int>(cfg.get_long("FAS_HYST", 10));
  p.prime_bias = cfg.get_long("FAS_PRIME_BIAS", 0) != 0;
  p.min_dwell_ms = static_cast<int>(cfg.get_long("FAS_MIN_DWELL_SEC", 1)) * 1000;
  // 负载阈值（未启用 FPS 模式时的回退路径）
  p.up = static_cast<int>(cfg.get_long("FAS_LOAD_UP", cfg.get_long("AUX_UP", 70)));
  p.down = static_cast<int>(cfg.get_long("FAS_LOAD_DOWN", cfg.get_long("AUX_DOWN", 40)));
  p.floor_pct = static_cast<int>(cfg.get_long("FAS_FLOOR", cfg.get_long("AUX_FLOOR", 30)));
  p.sample_ms = static_cast<int>(cfg.get_long("FAS_SAMPLE_MS",
                                              cfg.get_long("AUX_SAMPLE_MS", 2000)));
  p.smooth_num = 3;
  p.smooth_den = 4;
  return p;
}

}  // namespace powerd
