#include "fas_fps.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace powerd {
namespace {

long wall_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool read_text(const std::string& path, std::string* out) {
  std::ifstream in(path);
  if (!in) return false;
  std::ostringstream ss; ss << in.rdbuf();
  *out = ss.str(); return true;
}

}  // namespace

bool parse_fps_token(const std::string& text, double* out) {
  if (!out) return false;
  char* end = nullptr;
  errno = 0;
  const char* p = text.c_str();
  while (*p && ((*p < '0' || *p > '9') && *p != '.' && *p != '-')) ++p;
  if (!*p) return false;
  const double v = std::strtod(p, &end);
  if (end == p || errno == ERANGE || !std::isfinite(v) || v <= 0.0) return false;
  *out = v; return true;
}

bool parse_fps_from_log(const std::string& text, double* out) {
  // Prefer an explicit fps= token; otherwise accept a number before "fps".
  const auto pos = text.rfind("fps");
  if (pos != std::string::npos) {
    std::string left = text.substr(pos > 32 ? pos - 32 : 0, pos);
    if (parse_fps_token(left, out)) return true;
  }
  return parse_fps_token(text, out);
}

FasFpsObserver::FasFpsObserver(std::string run_dir) : run_dir_(std::move(run_dir)) {}

bool FasFpsObserver::refresh() {
  if (injected_valid_) { fps_ = injected_; return true; }

  std::string text;
  bool got_fps = false;
  const std::string fpath = fps_file_.empty() ? run_dir_ + "/fps" : fps_file_;
  if (read_text(fpath, &text)) {
    double v = 0.0;
    if (parse_fps_token(text, &v)) { fps_ = v; got_fps = true; }
  }

  // 无论 fps 文件是否可用，都必须刷新帧戳：
  //   * SceneLikeController 用 frame_stamp 的**变化**判断「有没有新帧」，
  //     停帧超过 FAS_JANK_MS 时按长帧处理（卡顿→升频）；
  //   * 旧实现 fps 文件读到就 return，last_frame_ms_ 永远是 -1，
  //     整条 stalled/jank 检测是死代码（游戏卡死时只会持续降频）。
  const std::string tpath = frame_file_.empty() ? run_dir_ + "/last_frame_ms" : frame_file_;
  if (!read_text(tpath, &text)) return got_fps;
  double token = 0.0;
  if (!parse_fps_token(text, &token)) return got_fps;
  const long frame = static_cast<long>(token);
  const long now = wall_ms();
  bool got_delta = false;
  if (prev_frame_ms_ >= 0 && frame > prev_frame_ms_) {
    const long delta = frame - prev_frame_ms_;
    if (delta > 0 && delta < 10000) {
      // fps 文件缺失/坏了才用帧间隔推算；正常情况不覆盖 fas-rs 的 fps
      if (!got_fps) fps_ = 1000.0 / static_cast<double>(delta);
      got_delta = true;
    }
  }
  prev_frame_ms_ = frame;
  prev_frame_wall_ms_ = now;
  last_frame_ms_ = frame;
  return got_fps || got_delta;
}

}  // namespace powerd
