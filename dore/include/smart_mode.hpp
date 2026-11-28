#pragma once

#include <array>
#include <string>

namespace powerd {

enum class SmartState {
  kDeepIdle = 0,
  kLightIdle,
  kModerate,
  kHeavy,
  kSustained,
  kGaming,
  kCount,
};

struct SmartParams {
  bool enabled = false;
  int moderate_load = 60;
  int heavy_load = 85;
  int temp_high = 75;
  bool game_hint = true;
  bool learn = true;
  int learn_rate = 6;
  int alpha = 0;
  int alpha_min = -8;
  int alpha_max = 8;
  // 0 = follow built-in curve; otherwise a global ceiling for that cluster.
  std::array<int, 4> cpu_cap{{0, 0, 0, 0}};  // little/mid/mid2/big
  int gpu_cap = 0;
};

struct SmartDecision {
  SmartState state = SmartState::kDeepIdle;
  std::array<int, 4> cpu_pct{{45, 50, 55, 45}};
  int gpu_pct = 40;
  bool changed = false;
};

class SmartController {
 public:
  void configure(const SmartParams& params, const std::string& learn_file);
  void reset();
  SmartDecision tick(int load, int gpu_load, int temp, bool screen_on, bool game,
                     bool fg_not_game, long now_ms);

  bool enabled() const { return params_.enabled; }
  SmartState state() const { return state_; }
  int alpha() const { return alpha_; }
  const char* state_name() const;

 private:
  SmartDecision decide(int load, int gpu_load, int temp, bool screen_on, bool game,
                       bool fg_not_game, long now_ms);
  void load_learned();
  void save_learned();

  SmartParams params_;
  std::string learn_file_;
  SmartState state_ = SmartState::kDeepIdle;
  SmartState pending_ = SmartState::kDeepIdle;
  int pending_ticks_ = 0;
  long entered_ms_ = 0;
  long last_learn_ms_ = 0;
  int alpha_ = 0;
};

}  // namespace powerd
