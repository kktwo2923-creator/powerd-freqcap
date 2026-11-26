#include "logger.hpp"

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/stat.h>

namespace powerd {

Logger& Logger::instance() { static Logger l; return l; }

void Logger::log_throttled(LogLevel l, const std::string& key, int interval_ms,
                           const std::string& msg) {
  using namespace std::chrono;
  const long now = static_cast<long>(
      duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
  ThrottleState& st = throttle_[key];
  if (st.last_ms > 0 && now - st.last_ms < interval_ms) {
    ++st.suppressed;
    return;
  }
  std::string out = msg;
  if (st.suppressed > 0) {
    out += "（同类日志已抑制 " + std::to_string(st.suppressed) + " 次）";
    st.suppressed = 0;
  }
  st.last_ms = now;
  log(l, out);
}

std::string now_timestamp() {
  auto now = std::chrono::system_clock::now();
  auto t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  std::ostringstream o;
  o << std::put_time(&tm, "%Y-%m-%d %H:%M:%S");
  return o.str();
}

// 与 APP 日志面板一致：中文级别 + “时间 级别 -> 内容”
std::string level_name(LogLevel l) {
  switch (l) {
    case LogLevel::kDebug: return "调试";
    case LogLevel::kInfo: return "信息";
    case LogLevel::kWarn: return "警告";
    default: return "错误";
  }
}

// 日志体积上限 1 MB：超过就只保留最后 256 KB，避免长期运行把文件撑爆。
// 不重建文件句柄（stdout 由 service.sh 重定向），直接截断+回填尾部内容。
void Logger::trim_if_needed(long max_bytes, long keep_bytes) {
  if (log_path_.empty()) return;
  struct stat st{};
  if (::stat(log_path_.c_str(), &st) != 0) return;
  if (st.st_size <= max_bytes) return;

  std::ifstream in(log_path_, std::ios::binary);
  if (!in) return;
  const long size = static_cast<long>(st.st_size);
  const long from = size > keep_bytes ? size - keep_bytes : 0;
  in.seekg(from);
  std::string tail((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();

  // 尽量从行首开始，避免半行
  size_t nl = tail.find('\n');
  if (nl != std::string::npos) tail.erase(0, nl + 1);

  std::ofstream out(log_path_, std::ios::binary | std::ios::trunc);
  if (!out) return;
  out << tail;
}

void Logger::log(LogLevel l, const std::string& msg) {
  if (static_cast<int>(l) < static_cast<int>(level_)) return;
  std::cerr << now_timestamp() << " " << level_name(l) << " -> " << msg << '\n';
  // 每 200 条检查一次体积，避免频繁 stat
  if (++counter_ % 200 == 0) trim_if_needed();
}

}  // namespace powerd
