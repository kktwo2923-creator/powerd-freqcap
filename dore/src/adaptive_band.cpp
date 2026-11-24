#include "adaptive_band.hpp"

#include <fstream>
#include <sstream>

#include "logger.hpp"
#include "sampler.hpp"

namespace powerd {

void BandCalibrator::observe(int load, long cur_freq, long hw_max, bool hot, long dt_ms) {
  if (hw_max <= 0 || cur_freq <= 0 || dt_ms <= 0) return;
  if (hot && hot_temp_c_ > 0) st_.hot_rounds += 1;
  st_.rounds += 1;
  st_.window_ms += dt_ms;
  // "贴上限"判定：当前频率 >= 上限频点（按校准出来的百分比换算）的 97%
  const long ceil_freq = hw_max * st_.soft_pct / 100;
  if (ceil_freq > 0 && cur_freq * 100 >= ceil_freq * 97) st_.pinned_ms += dt_ms;
  (void)load;   // 负载暂时不参与决策（只做记录，留给后续做"约束有效性"判断）
}

bool BandCalibrator::tick(long now_ms) {
  if (st_.last_eval_ms == 0) {
    st_.last_eval_ms = now_ms;
    return false;
  }
  if (now_ms - st_.last_eval_ms < interval_ms_) return false;
  st_.last_eval_ms = now_ms;
  const long win = st_.window_ms;
  if (win <= 0 || st_.rounds <= 0) return false;
  const double pinned = static_cast<double>(st_.pinned_ms) / static_cast<double>(win);
  const bool was_hot = st_.hot_rounds > 0;
  int next = st_.soft_pct;
  if (pinned >= pinned_ratio_) {
    if (was_hot) {
      next = st_.soft_pct - step_;
    } else {
      next = st_.soft_pct + step_;
    }
  }
  if (next < min_pct_) next = min_pct_;
  if (next > max_pct_) next = max_pct_;
  // 重置窗口
  st_.window_ms = 0;
  st_.pinned_ms = 0;
  st_.hot_rounds = 0;
  st_.rounds = 0;
  if (next == st_.soft_pct) return false;
  const int old = st_.soft_pct;
  st_.soft_pct = next;
  if (next > old) st_.ups += 1; else st_.downs += 1;
  Logger::instance().info("自适应甜点：" + std::to_string(old) + "% -> " + std::to_string(next) +
                          "%（窗口内贴上限 " + std::to_string(static_cast<int>(pinned * 100)) +
                          "%" + (was_hot ? "，有热事件" : "，无热事件") + "）");
  return true;
}

bool BandCalibrator::load_from(const std::string& path) {
  std::ifstream f(path);
  if (!f) return false;
  std::string line;
  int pct = 0;
  while (std::getline(f, line)) {
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = line.substr(0, eq);
    const std::string v = line.substr(eq + 1);
    if (k == "soft_pct") {
      try { pct = std::stoi(v); } catch (...) { pct = 0; }
    }
  }
  if (pct <= 0) return false;
  if (pct < min_pct_) pct = min_pct_;
  if (pct > max_pct_) pct = max_pct_;
  st_.soft_pct = pct;
  Logger::instance().info("自适应甜点：沿用上次学到的 " + std::to_string(pct) + "%");
  return true;
}

bool BandCalibrator::save_to(const std::string& path) const {
  std::ofstream f(path, std::ios::trunc);
  if (!f) return false;
  f << "soft_pct=" << st_.soft_pct << "\n";
  f << "ups=" << st_.ups << "\n";
  f << "downs=" << st_.downs << "\n";
  return static_cast<bool>(f);
}

}  // namespace powerd
