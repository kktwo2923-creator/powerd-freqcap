// 极简日志：带时间戳、级别与前缀；支持按大小自动裁剪
#pragma once

#include <map>
#include <string>

namespace powerd {

enum class LogLevel { kDebug = 0, kInfo = 1, kWarn = 2, kError = 3 };

class Logger {
 public:
  static Logger& instance();

  void set_level(LogLevel l) { level_ = l; }
  LogLevel level() const { return level_; }
  void set_tag(const std::string& t) { tag_ = t; }
  const std::string& tag() const { return tag_; }

  // 日志文件路径（用于体积控制）；为空表示不检查
  void set_log_path(const std::string& p) { log_path_ = p; }
  const std::string& log_path() const { return log_path_; }

  // 超过上限时把文件裁剪到最后 keep_bytes 字节（保留最近内容）
  void trim_if_needed(long max_bytes = 1024 * 1024, long keep_bytes = 256 * 1024);

  void log(LogLevel l, const std::string& msg);

  // 限流日志：同一个 key 在 interval_ms 内只输出一次，恢复输出时附带被抑制的次数。
  // 用于每轮都可能重复的告警（/proc/stat 读失败、节点写失败等），
  // 避免刷日志把存储和 CPU 白耗掉。
  void log_throttled(LogLevel l, const std::string& key, int interval_ms,
                     const std::string& msg);
  void debug(const std::string& m) { log(LogLevel::kDebug, m); }
  void info(const std::string& m) { log(LogLevel::kInfo, m); }
  void warn(const std::string& m) { log(LogLevel::kWarn, m); }
  void error(const std::string& m) { log(LogLevel::kError, m); }

 private:
  LogLevel level_ = LogLevel::kInfo;
  std::string tag_ = "powerd";
  std::string log_path_;
  long counter_ = 0;
  struct ThrottleState {
    long last_ms = 0;
    int suppressed = 0;
  };
  std::map<std::string, ThrottleState> throttle_;
};

std::string now_timestamp();
std::string level_name(LogLevel l);

}  // namespace powerd
