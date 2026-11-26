// 温度趋势预测（参考 AZenith thermalcore 的 ΔT 模型，简化成带限线性外推）
//
// 为什么不是「当前温度 ≥ 阈值才降档」：
//   温度是滞后的。等读到 75℃ 再降档，芯片里的热量还要继续爬 5~15 秒，
//   实际峰值往往高出 3~8℃，随后是更深的降频（掉帧）。
// AZenith 的做法是学「温度增量 ΔT」而不是绝对温度，用预测值提前给控制器偏置。
// 这里保留最小可用版本：对最近温度做带限 EMA 斜率，外推 horizon 秒，
// 上限 max_rise（防止一次瞬时毛刺把频率按住不放）。
#pragma once

namespace powerd {

class ThermalTrend {
 public:
  // horizon_sec     ：外推多少秒
  // max_rise_c      ：预测最多比实测高多少度（斜率外推 + 负载/充电偏置的总上限）
  // load_bias_c     ：负载 100% 时额外抬多少度（50% 以下不抬），0 = 关闭
  // charge_bias_c   ：充电时额外抬多少度，0 = 关闭
  void configure(int horizon_sec, double max_rise_c, double load_bias_c = 0.0,
                 double charge_bias_c = 0.0) {
    horizon_sec_ = horizon_sec > 0 ? horizon_sec : 0;
    max_rise_c_ = max_rise_c > 0 ? max_rise_c : 0;
    load_bias_c_ = load_bias_c > 0 ? load_bias_c : 0;
    charge_bias_c_ = charge_bias_c > 0 ? charge_bias_c : 0;
    reset();
  }

  void reset() {
    last_ms_ = 0;
    last_temp_ = 0;
    slope_ = 0.0;
    primed_ = false;
  }

  bool enabled() const { return horizon_sec_ > 0 && max_rise_c_ > 0; }

  // 兼容旧调用：不带负载/充电信息
  int update(int temp_c, long now_ms) { return update(temp_c, -1, false, now_ms); }

  // 喂一次实测温度（℃）+ 全机负载（0-100，-1=未知）+ 是否在充电，返回预测温度（℃）。
  // 温度不可读时返回 0 并复位。
  int update(int temp_c, int load_pct, bool charging, long now_ms) {
    if (!enabled() || temp_c <= 0) {
      reset();
      return temp_c > 0 ? temp_c : 0;
    }
    if (!primed_) {
      primed_ = true;
      last_ms_ = now_ms;
      last_temp_ = temp_c;
      slope_ = 0.0;
      return temp_c;
    }
    const long dt_ms = now_ms - last_ms_;
    if (dt_ms < 500) return predict(temp_c, load_pct, charging);   // 采样太密：沿用旧斜率
    const double dt = static_cast<double>(dt_ms) / 1000.0;
    double inst = (static_cast<double>(temp_c) - last_temp_) / dt;   // ℃/s
    // 限幅：单次抖动（读到不同热区、四舍五入）不应被当成 2℃/s 的升温
    if (inst > 2.0) inst = 2.0;
    if (inst < -2.0) inst = -2.0;
    slope_ = primed_slope_ ? (slope_ * 0.7 + inst * 0.3) : inst;
    primed_slope_ = true;
    last_ms_ = now_ms;
    last_temp_ = temp_c;
    return predict(temp_c, load_pct, charging);
  }

  double slope_c_per_min() const { return slope_ * 60.0; }

 private:
  int predict(int temp_c, int load_pct, bool charging) const {
    if (!primed_slope_) return temp_c;
    double rise = slope_ * static_cast<double>(horizon_sec_);
    if (rise < 0.0) rise = 0.0;               // 降温时不"反向"抬温度
    if (rise > max_rise_c_) rise = max_rise_c_;
    // 负载偏置：>50% 才开始加，100% 时加满 load_bias_c；
    // 充电本身就在持续放热，额外加 charge_bias_c。
    if (load_pct > 50 && load_bias_c_ > 0.0) {
      rise += (load_pct - 50) / 50.0 * load_bias_c_;
    }
    if (charging && charge_bias_c_ > 0.0) rise += charge_bias_c_;
    if (rise > max_rise_c_) rise = max_rise_c_;   // 偏置也算在总上限里
    return temp_c + static_cast<int>(rise + 0.5);
  }

  int horizon_sec_ = 0;
  double max_rise_c_ = 0.0;
  double load_bias_c_ = 0.0;
  double charge_bias_c_ = 0.0;
  long last_ms_ = 0;
  int last_temp_ = 0;
  double slope_ = 0.0;      // ℃/s
  bool primed_ = false;     // 有基准样本
  bool primed_slope_ = false;
};

}  // namespace powerd
