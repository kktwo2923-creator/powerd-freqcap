// FAS 帧率观测源：接入 fas-rs 输出或外部注入的 fps。
//
// 场景：
//   1. fas-rs 把帧数据写入 run_dir 下的文件（last_frame_ms / fps），
//      powerd 周期性读取它；
//   2. 无法访问 fas-rs 输出时，外部（launcher / 测试）可直接注入 fps；
//   3. 两者都没有 -> 无观测（fps <= 0），SceneLikeController 回落到负载阈值模式。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace powerd {

// 读取 fas-rs 帧率观测。
// 支持的来源（按优先级）：
//   1. <run_dir>/fps            —— 纯数字文件（如 "59.7"）
//   2. <run_dir>/last_frame_ms  —— 最近一帧时间戳，按相邻两次差值换算 FPS
//   3. <run_dir>/fas.cmd 对应的 stdout 日志尾部（可选，默认关闭）
class FasFpsObserver {
 public:
  explicit FasFpsObserver(std::string run_dir = "/run/powerd-fas");

  const std::string& run_dir() const { return run_dir_; }
  void set_run_dir(const std::string& d) { run_dir_ = d; }

  // 读取一次观测。返回 true 表示本次拿到了有效帧率（>0）。
  bool refresh();

  // 最近一次有效 FPS（无观测时 <= 0）
  double fps() const { return fps_; }

  // 外部注入帧率（优先级高于文件读取）。传入 <= 0 表示清除注入。
  void inject_fps(double fps) { injected_ = fps; injected_valid_ = fps > 0; }
  bool has_injected() const { return injected_valid_; }

  // 最近一次成功读到的帧时间戳（ms），无则 -1
  long last_frame_ms() const { return last_frame_ms_; }

  // 供测试：指定帧时间戳文件路径（覆盖 run_dir 默认推导）
  void set_frame_file(const std::string& path) { frame_file_ = path; }
  void set_fps_file(const std::string& path) { fps_file_ = path; }

 private:
  std::string run_dir_;
  std::string fps_file_;
  std::string frame_file_;
  double fps_ = 0.0;
  long last_frame_ms_ = -1;
  long prev_frame_ms_ = -1;
  long prev_frame_wall_ms_ = -1;
  bool injected_valid_ = false;
  double injected_ = 0.0;
};

// 从一行文本里解析浮点数（解析失败返回 false）
bool parse_fps_token(const std::string& text, double* out);

// 从 fas-rs 的 stdout 尾部文本中提取帧率（形如 "fps=59.7" 或 "59.7 fps"）。
bool parse_fps_from_log(const std::string& text, double* out);

}  // namespace powerd
