// 甜点档自适应（可选，PROFILE_SELF_CALIBRATE=1）
//
// 背景：profile 里的 soft_limit_pct=72 / floor_pct=40 是 8E5 模块在 SM8850 上的实测值，
// 换成别的 SoC 或别的散热条件未必合适。与其让用户手调，不如让引擎自己学：
//
//   观察"中间/性能簇"每个窗口的行为：
//     * 长时间贴着我们设的上限跑（说明被我们限制住了）+ 有热事件  -> 上限下调一档
//     * 长时间贴上限跑 + 窗口内没有热事件、也没有掉帧            -> 上限上调一档
//     * 大部分时间都在上限以下（我们没起约束作用）                -> 不动
//   学到的百分比落在 [min_pct, max_pct]（默认 50~90），并且落盘到
//   <mod_dir>/run/band_learned.conf，重启后接着用。
//
// 注意：这不是"功耗基准测试"，只依据可观测信号（负载、频率、温度）做慢速反馈，
// 所以变化是每个窗口最多 step%（默认 2），不会来回跳。
#pragma once

#include <string>

namespace powerd {

struct BandParam {
  int soft_pct = 72;   // 中间/性能簇上限百分比
  int floor_pct = 40;  // prime 簇下限百分比
};

struct BandLearnState {
  int soft_pct = 72;
  long last_eval_ms = 0;
  long window_ms = 0;       // 本窗口累计观察时长
  long pinned_ms = 0;       // 贴上限的时长
  int hot_rounds = 0;       // 窗口内温度超阈值的次数
  int rounds = 0;           // 窗口内观察次数
  int ups = 0, downs = 0;   // 累计上调/下调次数
};

class BandCalibrator {
 public:
  void configure(int interval_sec, int step, int min_pct, int max_pct, int hot_temp_c,
                 double pinned_ratio) {
    interval_ms_ = (interval_sec > 0 ? interval_sec : 300) * 1000;
    step_ = (step > 0 ? step : 2);
    min_pct_ = min_pct > 0 ? min_pct : 50;
    max_pct_ = max_pct > 0 ? max_pct : 90;
    if (max_pct_ < min_pct_) max_pct_ = min_pct_;
    hot_temp_c_ = hot_temp_c;
    pinned_ratio_ = pinned_ratio > 0.0 ? pinned_ratio : 0.6;
  }
  int soft_pct() const { return st_.soft_pct; }
  int hot_temp_c() const { return hot_temp_c_; }
  const BandLearnState& state() const { return st_; }

  // 每次采样喂一条：当前簇负载、当前频率、该簇硬件上限、是否有热事件、距上次的时间
  void observe(int load, long cur_freq, long hw_max, bool hot, long dt_ms);
  // 到了窗口就结算；返回 true 表示上限变了
  bool tick(long now_ms);

  bool load_from(const std::string& path);
  bool save_to(const std::string& path) const;

 private:
  long interval_ms_ = 300000;
  int step_ = 2;
  int min_pct_ = 50;
  int max_pct_ = 90;
  int hot_temp_c_ = 0;
  double pinned_ratio_ = 0.6;
  BandLearnState st_;
};

}  // namespace powerd
