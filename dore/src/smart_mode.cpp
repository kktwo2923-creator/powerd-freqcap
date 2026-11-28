#include "smart_mode.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace powerd {
namespace {
constexpr int kStateCount = static_cast<int>(SmartState::kCount);
constexpr std::array<int, kStateCount> kCpuCurve = {{45, 60, 75, 90, 80, 100}};
constexpr std::array<int, kStateCount> kCpuLow = {{30, 40, 55, 70, 65, 90}};
constexpr std::array<int, kStateCount> kGpuCurve = {{40, 45, 60, 85, 80, 100}};
constexpr std::array<int, kStateCount> kGpuLow = {{30, 35, 45, 65, 60, 90}};
constexpr const char* kNames[kStateCount] = {
    "DEEP_IDLE", "LIGHT_IDLE", "MODERATE", "HEAVY", "SUSTAINED", "GAMING"};

int clamp_pct(int v) { return std::max(1, std::min(100, v)); }
int blend(int base, int low, int alpha) {
  return low + (base - low) * (1000 - alpha) / 1000;
}
long dwell_ms(SmartState s) {
  switch (s) {
    case SmartState::kHeavy: return 8000;
    case SmartState::kSustained: return 24000;
    case SmartState::kGaming: return 25000;
    default: return 0;
  }
}
}  // namespace

void SmartController::configure(const SmartParams& params, const std::string& learn_file) {
  params_ = params;
  learn_file_ = learn_file;
  params_.moderate_load = std::max(1, std::min(99, params_.moderate_load));
  params_.heavy_load = std::max(params_.moderate_load + 1,
                                std::min(100, params_.heavy_load));
  params_.temp_high = std::max(40, std::min(100, params_.temp_high));
  params_.learn_rate = std::max(0, std::min(100, params_.learn_rate));
  alpha_ = std::max(params_.alpha_min, std::min(params_.alpha_max, params_.alpha));
  load_learned();
  reset();
}

void SmartController::reset() {
  state_ = SmartState::kDeepIdle;
  pending_ = SmartState::kDeepIdle;
  pending_ticks_ = 0;
  entered_ms_ = 0;
  last_learn_ms_ = 0;
}

void SmartController::load_learned() {
  if (!params_.learn || learn_file_.empty()) return;
  std::ifstream f(learn_file_);
  int a = 0;
  if (f >> a) alpha_ = std::max(params_.alpha_min, std::min(params_.alpha_max, a));
}

void SmartController::save_learned() {
  if (!params_.learn || learn_file_.empty()) return;
  std::ofstream f(learn_file_, std::ios::trunc);
  if (f) f << alpha_ << '\n';
}

const char* SmartController::state_name() const {
  const int i = static_cast<int>(state_);
  return kNames[i < 0 || i >= kStateCount ? 0 : i];
}

SmartDecision SmartController::decide(int load, int gpu_load, int temp, bool screen_on,
                                      bool game, bool fg_not_game, long now_ms) {
  SmartDecision d;
  d.state = state_;
  d.changed = false;
  if (!params_.enabled) return d;

  SmartState want = SmartState::kDeepIdle;
  if (!screen_on) {
    want = SmartState::kDeepIdle;
  } else if (game && params_.game_hint) {
    want = SmartState::kGaming;
  } else if (temp >= params_.temp_high) {
    want = SmartState::kSustained;
  } else if (load >= params_.heavy_load || gpu_load >= 85) {
    want = SmartState::kHeavy;
  } else if (load >= params_.moderate_load || gpu_load >= 60) {
    want = SmartState::kModerate;
  } else if (load >= 15 || gpu_load >= 30) {
    want = SmartState::kLightIdle;
  }
  // A positively classified non-game must not be promoted by GPU alone.
  if (fg_not_game && want == SmartState::kHeavy && load < params_.heavy_load)
    want = SmartState::kModerate;

  if (game && params_.game_hint && screen_on && state_ != SmartState::kGaming) {
    state_ = SmartState::kGaming;
    pending_ = SmartState::kGaming;
    pending_ticks_ = 0;
    entered_ms_ = now_ms;
    d.changed = true;
  } else if (want != state_) {
    if (pending_ != want) {
      pending_ = want;
      pending_ticks_ = 0;
    }
    ++pending_ticks_;
    const bool up = want > state_;
    const int window = up ? 2 : 5;
    const bool dwell_ok = entered_ms_ == 0 || now_ms - entered_ms_ >= dwell_ms(state_);
    if (pending_ticks_ >= window && dwell_ok) {
      state_ = want;
      pending_ticks_ = 0;
      entered_ms_ = now_ms;
      d.changed = true;
    }
  } else {
    pending_ = want;
    pending_ticks_ = 0;
  }

  if (params_.learn && last_learn_ms_ == 0) last_learn_ms_ = now_ms;
  if (params_.learn && now_ms - last_learn_ms_ >= 300000) {
    int delta = 0;
    if (temp >= params_.temp_high || load >= 90) delta = 2;
    else if (temp > 0 && temp < 45 && load < 30) delta = -1;
    if (delta != 0) {
      alpha_ = std::max(params_.alpha_min,
                        std::min(params_.alpha_max,
                                 alpha_ + delta * std::max(1, params_.learn_rate) / 6));
      save_learned();
    }
    last_learn_ms_ = now_ms;
  }

  const int si = static_cast<int>(state_);
  const int base_cpu = blend(kCpuCurve[si], kCpuLow[si], alpha_);
  const int base_gpu = blend(kGpuCurve[si], kGpuLow[si], alpha_);
  for (int i = 0; i < 4; ++i) {
    int pct = base_cpu;
    if (i == 1) pct = std::min(100, pct + 5);
    if (i == 2) pct = std::min(100, pct + 10);
    if (params_.cpu_cap[i] > 0) pct = std::min(pct, params_.cpu_cap[i]);
    d.cpu_pct[i] = clamp_pct(pct);
  }
  d.gpu_pct = clamp_pct(params_.gpu_cap > 0 ? std::min(base_gpu, params_.gpu_cap) : base_gpu);
  d.state = state_;
  return d;
}

SmartDecision SmartController::tick(int load, int gpu_load, int temp, bool screen_on,
                                    bool game, bool fg_not_game, long now_ms) {
  return decide(load, gpu_load, temp, screen_on, game, fg_not_game, now_ms);
}

}  // namespace powerd
