// GPU 频率控制：kgsl / devfreq 节点发现、上限执行与恢复
#pragma once

#include <string>
#include <vector>

namespace powerd {

// 一个 GPU 的 sysfs 描述（按可用性从多条路径中挑选）
struct GpuDevice {
  std::string name;             // 例如 "kgsl-3d0"
  std::string model;            // gpu_model，探测不到为空
  std::string base_path;        // /sys/class/kgsl/kgsl-3d0
  std::string max_path;         // 可写的上限节点
  std::string max_pwrlevel_path;// kgsl 档位上限（0=最高档）。**实际限制看它**：
                                // 只写 max_gpuclk 的话，perfd 会按 max_pwrlevel=0
                                // 随时把频率顶回最高档，表现为「配置的 GPU 上限不生效」。
  std::string cur_path;         // 当前频率节点（可读）
  std::string min_path;         // 下限节点（kgsl 用 min_gpuclk / 部分平台 gpu_min_clock）
  bool min_is_mhz = false;      // 下限节点单位是 MHz（kgsl / gpu_min_clock）
  bool max_is_mhz = false;      // 上限节点单位是 MHz（/sys/kernel/gpu/gpu_max_clock）
  bool max_readonly = false;    // 上限节点是 0444，写入前要 chmod（kgsl max_gpuclk/max_pwrlevel）
  std::vector<long> freqs;      // 可用频率（Hz，降序）
  long hardware_max = 0;        // 硬件上限（Hz）
  long hardware_min = 0;        // 硬件下限（Hz，= 频率表最低频）
  long original_min = 0;        // 模块启动时读到的下限（Hz）。压回以它为基准：
                                // 直接压到 hardware_min 会把厂商默认下限（如 300MHz）也压掉，
                                // 表现为「GPU 最小频率」永远比原厂低一截。
  long current_max = 0;         // 当前上限（Hz）
  bool valid = false;
};

// 发现 GPU 设备；找不到返回 valid=false
GpuDevice discover_gpu_device();

// 读取 gpu.max_path 并统一换成 Hz（失败或 raw<=0 返回 0）。
long read_gpu_max_hz(const GpuDevice& gpu);

// 按百分比计算 GPU 上限（向下吸附到可用频点）
long gpu_cap_for_pct(const GpuDevice& gpu, int pct);

// GPU 下限（min_clock / min_pwrlevel）巡检：厂商 perfd/fpsgo 会把下限抬起来，
// 抬高了就压回硬件最低频，并带退避防抖（连续压回多次后逐步拉长巡检间隔）。
// 只有「非游戏态」才调用 —— 游戏态要把 GPU 完全交给系统。
class GpuMinPatrol {
 public:
  explicit GpuMinPatrol(bool dry_run) : dry_run_(dry_run) {}

  // 返回 true 表示本轮发生了压回
  bool tick(const GpuDevice& gpu, long now_ms);

  void reset();                     // 退出退避并清零（进游戏/退出时调用）
  const char* status_text() const;  // 供日志用
  long push_count() const { return hits_; }
  long backoff() const { return backoff_; }

 private:
  bool write_floor(const GpuDevice& gpu, long target_hz);
  void flush_summary(long now_ms);

  bool dry_run_ = false;
  long hits_ = 0;          // 连续压回次数
  long backoff_ = 1;       // 当前巡检间隔（周期数）
  long skip_ = 0;          // 退避期内剩余跳过的周期数
  long sum_ = 0;           // 当前窗口内未记日志的压回次数
  long sum_ts_ = 0;
  long last_ts_ = 0;
  static constexpr long kWindowMs = 600000;   // 10 分钟窗口
};

// 写 GPU 上限节点；dry-run 只记录日志
class GpuCapExecutor {
 public:
  GpuCapExecutor(bool dry_run, const GpuDevice& gpu);

  bool apply(long cap_hz, long current_hz);
  // kgsl 的频率节点没变，但 max_pwrlevel 被厂商放开时仍需纠正。
  bool pwrlevel_needs(long cap_hz) const;
  bool restore(long original_hz);
  bool dry_run() const { return dry_run_; }

  long write_count() const { return write_count_; }
  long skip_count() const { return skip_count_; }
  long error_count() const { return error_count_; }

 private:
  bool write(long value, long current);

  bool dry_run_ = false;
  GpuDevice gpu_;
  long write_count_ = 0, skip_count_ = 0, error_count_ = 0;
  long err_logged_ = 0;   // 同一目标值只报一次写入失败，避免刷屏
};

}  // namespace powerd
