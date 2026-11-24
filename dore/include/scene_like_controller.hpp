// Scene 风格统一控制器：FAS 与 AUX 共用同一套自适应升降档逻辑
//
// 关键点：
//   * 决策输入统一为 "目标 vs 观测" 的误差，而非硬性百分比 cap。
//   * FAS 侧走帧时间闭环（对齐 fas-rs 4.9.1 framework/scheduler/looper/policy）：
//       margin   = base × target/60
//       target'  = clamp(target + thermal_offset, 0, target) + util_offset
//       adjusted = target' - margin
//       control  = (frame_ms × adjusted − 1000 ms) × kp          [kHz]
//       want     = cur + control
//       want     = min(want, cur × util / 0.5)                   [非 jank 且有 util]
//       want     = clamp(want, max簇 ±FAS_CLUSTER_SPREAD_MHZ)     [防簇间倒挂]
//     控制量再吸附到频点表并 clamp 到 [cap_index, floor_index]。
//   * AUX / FAS 未配目标帧率时仍走负载阈值 + 步进（老行为，保持不变）。
//   * 输出统一交给 planner 收敛（PolicyPlanTarget）。
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "sampler.hpp"

namespace powerd {

// 控制器来源
enum class ControlSource { kAux, kFas };

// 统一参数：AUX_* 与 FAS_* 两套键都映射到这里
struct SceneLikeParams {
  bool enabled = true;
  ControlSource source = ControlSource::kAux;

  // 负载阈值模式（source == kAux 使用 up/down/hyst）
  int up = 70;    // AUX_UP / FAS_LOAD_UP
  int down = 40;  // AUX_DOWN / FAS_LOAD_DOWN
  int floor_pct = 30;  // AUX_FLOOR：最低驻留档位百分比

  // 步进与迟滞
  int step_up = 1;    // AUX_STEP_UP / FAS_STEP_UP
  int step_down = 1;  // AUX_STEP_DOWN / FAS_STEP_DOWN
  int hyst = 10;      // AUX_HYST / FAS_HYST

  // 目标 FPS 模式（source == kFas 使用）
  double target_fps = 0.0;   // FAS_TARGET_FPS（0 = 未启用 FPS 模式）
  double margin_fps = 0.0;   // FAS_MARGIN_FPS：死区半宽（FAS_MARGIN_BASE 为 0 时用）
  // 多档目标帧率（FAS_TARGET_FPS_LEVELS，升序）。匹配规则同 fas-rs：
  // fps < max(first-10,10) 视为无效；否则取第一个 fps ≤ level+3 的档；越界取最后一档。
  std::vector<double> target_levels;

  // ---- 帧时间闭环（P0，对齐 fas-rs controll.rs / cpu_common）----
  double kp = 0.0003;          // FAS_KP：误差 → kHz 增益（等价 300 Hz / (ms·fps) 误差）
  double margin_base = 0.0;    // FAS_MARGIN_BASE：>0 时按 target/60 缩放（Scene 四档 3/1/0/0）
  double util_low = 0.10;      // FAS_UTIL_LOW：≤ 该值 → util_offset 归零
  double util_mid = 0.55;      // FAS_UTIL_MID：≤ 该值 → util_offset −step
  double util_high = 0.65;     // FAS_UTIL_HIGH：≥ 该值 → util_offset +step
  bool util_gate = true;       // FAS_UTIL_GATE：启用 min(cur+control, cur×util/0.5)
  double util_ref = 0.5;       // FAS_UTIL_REF：门限参考利用率（fas-rs 的 min_util 50%）
  double temp_step = 0.1;      // FAS_TEMP_STEP：温控 / util 每秒目标帧率偏移
  double temp_offset_min = -3.0;  // FAS_TEMP_OFFSET_MIN：温控偏移下限（fas-rs 靠 clamp(0,target) 兜底）
  double util_offset_min = -3.0;  // FAS_UTIL_OFFSET_MIN：util 偏移下限（fas-rs 固定 −3）
  int offset_update_ms = 1000;    // FAS_OFFSET_UPDATE_MS：温控/util 偏移的更新周期
  int jank_ms = 1000;          // FAS_JANK_MS：超过该时长没有新帧 → jank
  double jank_fps_tol = 2.0;   // FAS_JANK_FPS_TOL：fps < target − tol 也算 jank
  double idle_fps = 0.0;       // FAS_IDLE_FPS（0 = 关闭；空闲时用更低目标帧率）
  int ctrl_interval_ms = 0;    // FAS_CTRL_INTERVAL_MS：闭环重算间隔（0 = 每 tick 都算）
  int cluster_spread_mhz = 100;  // FAS_CLUSTER_SPREAD_MHZ：无 extra policy 时各簇限制在 max ±N MHz

  // 通用
  bool prime_bias = false;  // AUX_PRIME_BIAS / FAS_PRIME_BIAS
  int temp_c = 0;           // AUX_TEMP_C / FAS_TEMP_C：温度阈值（0 关闭）
  int sample_ms = 2000;
  int min_dwell_ms = 4000;  // AUX_MIN_DWELL_SEC / FAS_MIN_DWELL_SEC（只作用于步进路径）
  int smooth_num = 3;       // 平滑比分子（旧值权重）
  int smooth_den = 4;       // 平滑比分母（3:1）

  // 是否走帧时间闭环（source == kFas 且配了目标帧率）
  bool fas_law() const {
    return source == ControlSource::kFas && (target_fps > 0.0 || !target_levels.empty());
  }
};

// 单个 policy 的控制状态
struct SceneLikeState {
  std::string policy;
  std::vector<long> freqs;  // 降序，索引 0 = 最高频
  std::vector<int> cpus;
  int cap_index = 0;    // 允许的最高档位索引
  int floor_index = 0;  // 允许的最低档位索引
  int current_index = 0;
  double smooth_load = 0.0;  // 平滑负载 %
  double smooth_fps = 0.0;   // 平滑 FPS
  double frame_error = 0.0;  // 目标 - 实测（正数表示掉帧，需要升档）
  long last_change_ms = 0;
  long applied_max = 0;
  bool forced_down = false;  // 本轮是否被温度强制降档

  // ---- 帧时间闭环状态 ----
  double thermal_offset = 0.0;  // 温控累积偏移（fps，≤0）
  double util_offset = 0.0;     // util 反馈累积偏移（fps，∈[util_offset_min, 0]）
  double target_offset = 0.0;   // 两者之和（日志/测试用）
  long offset_ms = 0;           // 上次更新偏移的时刻
  long control_ms = 0;          // 上次重算 control 的时刻
  double target_fps_now = 0.0;  // 本轮生效的目标帧率（含档位匹配与偏移）
  double frame_ms = 0.0;        // 本轮观测到的帧时间
  double util = -1.0;           // 目标进程最重线程利用率（-1 = 未知）
  bool jank = false;            // 本轮是否判定掉帧（掉帧时忽略 util 门限）
  long control_khz = 0;         // 本轮控制量
  int decided_index = -1;       // 本轮 decide_index 的返回值（日志/测试用）
  long fas_freq = 0;            // 闭环内部的积分目标（未吸附到频点表，fas-rs 的 cur_fas_freq）
  long want_freq = 0;           // 簇间约束前的目标频率
  long cur_freq = 0;            // 实测 scaling_cur_freq（没喂进来时用档位频率）
  long last_frame_ms = 0;       // 最近一次观察到新帧的时刻
  long frame_stamp = -1;        // 帧计数/帧时间戳（没喂进来时 -1）
  long last_fps_ms = 0;         // 最近一次 fps 变化的时刻
  double prev_fps = -1.0;       // 上一轮 fps（用于判断"有没有新帧"）
};

// 单个 policy 的输出目标
struct SceneLikeTarget {
  std::string policy;
  long target_max = 0;
  int index = 0;
  double smooth_load = 0.0;
  double smooth_fps = 0.0;
  double frame_error = 0.0;
  bool changed = false;
  bool forced_down = false;
};

// Scene 风格统一控制器
class SceneLikeController {
 public:
  void configure(const SceneLikeParams& p) { params_ = p; }
  const SceneLikeParams& params() const { return params_; }

  void init_policies(const std::vector<CpuPolicy>& policies);

  // 执行一次 tick。sampler 提供负载；fps 为外部上报的当前帧率（<=0 表示无数据）；
  // temperature 为 ℃（0 = 不启用温控项）；util 为目标进程最重线程利用率
  // （单核 = 1.0，<0 表示未知 → 跳过 util 门限）；frame_stamp 为帧计数/时间戳
  // （<0 表示没有更细的帧信息，此时只按 fps 判 jank）。
  void tick(const CpuUtilSampler& sampler, long now_ms, double fps = 0.0,
            double temperature = 0.0, double util = -1.0, long frame_stamp = -1);

  std::vector<SceneLikeTarget> targets() const;

  void set_suspended(bool v) { suspended_ = v; }
  bool suspended() const { return suspended_; }

  // 各 policy 的日用封顶（CPU_PCT_* 换算）：cap_index 由此决定，
  // FAS 的闭环目标永远不会超过这个百分比（0/缺省 = 不额外限制，只受硬件上限约束）。
  void set_policy_tops(const std::map<std::string, long>& tops) { policy_tops_ = tops; }
  const std::map<std::string, long>& policy_tops() const { return policy_tops_; }

  // 各 policy 的实测当前频率（scaling_cur_freq）。util 门限按实测频率反推，
  // 没喂进来时退回控制器自己的目标档位频率。
  void set_current_freqs(const std::map<std::string, long>& m) { cur_freqs_ = m; }

  // 建议的主循环周期：帧时间闭环需要 1 s 量级，老步进路径沿用 sample_ms。
  int sample_ms() const;

  // 退出控制：恢复所有 policy 到硬件最大
  void reset_to_hardware_max();

  const std::vector<SceneLikeState>& states() const { return states_; }

  // 供测试：直接设置某 policy 的频率表
  void debug_set_policy(const std::string& name, const std::vector<long>& freqs,
                        const std::vector<int>& cpus);

  // 供测试：直接注入 FPS 观测
  void debug_set_fps(double fps) { last_fps_ = fps; }

  // 温度阈值（℃），0 表示不启用
  int temp_threshold_c() const { return params_.temp_c; }

 private:
  // 计算某个 policy 的目标索引（核心决策）。会在 st 上写入本轮状态
  // （jank / util / frame_ms / control_khz / want_freq / target_fps_now）。
  int decide_index(SceneLikeState& st, double load, double util, double fps,
                   long now_ms, double temperature, long cur_top);

  // 温控 + util 反馈 → 目标帧率偏移（每秒 ±temp_step，按 offset_update_ms 节流）
  void update_offsets(SceneLikeState& st, double util, long now_ms, double temperature);

  // 目标帧率档位匹配（多档时）
  double pick_target_fps(double fps) const;

  SceneLikeParams params_;
  std::vector<SceneLikeState> states_;
  std::map<std::string, long> cur_freqs_;
  std::map<std::string, long> policy_tops_;
  bool suspended_ = false;
  double last_fps_ = 0.0;
};

// 从配置对象构建 SceneLikeParams：AUX_* 与 FAS_* 两套键。
// aux 侧使用 AUX_*；fas 侧使用 FAS_*（FAS_TARGET_FPS/FAS_MARGIN_FPS/FAS_TEMP_C
// 兼容键 + 帧时间闭环键 FAS_KP/FAS_MARGIN_BASE/FAS_UTIL_*/FAS_TEMP_STEP/...）。
class ConfigLike {
 public:
  virtual ~ConfigLike() = default;
  virtual bool has(const std::string& key) const = 0;
  virtual long get_long(const std::string& key, long def) const = 0;
  virtual double get_double(const std::string& key, double def) const = 0;
  virtual bool get_bool(const std::string& key, bool def) const = 0;
  // 字符串键（逗号/空格分隔列表，如 FAS_TARGET_FPS_LEVELS）。
  // 默认返回 def，老实现不覆盖也能编译（此时多档目标帧率退化为单值）。
  virtual std::string get_str(const std::string& key, const std::string& def) const {
    (void)key;
    return def;
  }
};

SceneLikeParams build_aux_params(const ConfigLike& cfg);
SceneLikeParams build_fas_params(const ConfigLike& cfg);

}  // namespace powerd
