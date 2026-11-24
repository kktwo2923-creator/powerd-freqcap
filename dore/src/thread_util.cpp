#include "thread_util.hpp"

#include <dirent.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace powerd {
namespace {

// /proc/<pid>/task/<tid>/stat 里 comm 字段可能含空格和括号，必须先定位右括号，
// 再按空白切后面的数值字段（fmt-1 起算，utime=14、stime=15）。
bool parse_stat_ticks(const std::string& text, long* ticks) {
  const size_t rp = text.rfind(')');
  if (rp == std::string::npos || rp + 2 >= text.size()) return false;
  std::istringstream iss(text.substr(rp + 2));
  std::string tok;
  int field = 2;  // rp 之后第一个 token 是 state（第 3 个字段）
  long utime = -1, stime = -1;
  while (iss >> tok) {
    ++field;
    if (field == 14) utime = std::strtol(tok.c_str(), nullptr, 10);
    else if (field == 15) stime = std::strtol(tok.c_str(), nullptr, 10);
    if (field >= 15) break;
  }
  if (utime < 0 || stime < 0) return false;
  *ticks = utime + stime;
  return true;
}

// /proc/<pid>/task/<tid>/stat 的第 39 个字段是 processor（当前所在 CPU）
bool parse_stat_cpu(const std::string& text, int* cpu) {
  const size_t rp = text.rfind(')');
  if (rp == std::string::npos || rp + 2 >= text.size()) return false;
  std::istringstream iss(text.substr(rp + 2));
  std::string tok;
  int field = 2;
  while (iss >> tok) {
    ++field;
    if (field == 39) {
      *cpu = static_cast<int>(std::strtol(tok.c_str(), nullptr, 10));
      return true;
    }
  }
  return false;
}

bool read_text_file_local(const std::string& path, std::string* out) {
  std::ifstream in(path);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  *out = ss.str();
  return true;
}

long ticks_per_sec() {
  static const long v = [] {
    const long t = ::sysconf(_SC_CLK_TCK);
    return t > 0 ? t : 100;  // Android/Linux 默认 100
  }();
  return v;
}

bool read_text(const std::string& path, std::string* out) {
  std::ifstream in(path);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  *out = ss.str();
  return true;
}

}  // namespace

int find_app_pid(const std::string& pkg, const std::string& proc_root) {
  if (pkg.empty()) return -1;
  DIR* d = ::opendir(proc_root.c_str());
  if (!d) return -1;
  int exact = -1;
  int prefix_hit = -1;
  const std::string suffix = pkg + ":";
  struct dirent* e;
  while ((e = ::readdir(d)) != nullptr) {
    const std::string name = e->d_name;
    if (name.empty() || name[0] < '0' || name[0] > '9') continue;
    std::string cmd;
    if (!read_text(proc_root + "/" + name + "/cmdline", &cmd)) continue;
    // cmdline 是 \0 分隔的 argv；第一个字段就是进程名
    const std::string first = cmd.substr(0, cmd.find('\0'));
    // 真机上 cmdline 首字段就是包名；用绝对路径/脚本启动时退化成比 basename
    std::string base = first;
    const size_t slash = first.find_last_of('/');
    if (slash != std::string::npos) base = first.substr(slash + 1);
    if (first == pkg || base == pkg) {
      const int pid = std::atoi(name.c_str());
      // 主进程一般 pid 最小，取最小的精确匹配
      if (exact < 0 || pid < exact) exact = pid;
    } else if (first.rfind(suffix, 0) == 0) {
      const int pid = std::atoi(name.c_str());
      if (prefix_hit < 0 || pid < prefix_hit) prefix_hit = pid;
    }
  }
  ::closedir(d);
  return exact > 0 ? exact : prefix_hit;
}

std::string ThreadUtilSampler::stat_path(int tid) const {
  return proc_root_ + "/" + std::to_string(pid_) + "/task/" + std::to_string(tid) + "/stat";
}

bool ThreadUtilSampler::read_ticks(int tid, long* ticks) const {
  std::string text;
  if (!read_text(stat_path(tid), &text)) return false;
  return parse_stat_ticks(text, ticks);
}

void ThreadUtilSampler::set_pid(int pid) {
  if (pid == pid_) return;
  pid_ = pid;
  all_.clear();
  top_.clear();
  last_update_ms_ = 0;
  last_list_ms_ = 0;
  last_util_ = -1.0;
  hottest_tid_ = -1;
}

void ThreadUtilSampler::refresh_thread_list(long now_ms) {
  const std::string task_dir = proc_root_ + "/" + std::to_string(pid_) + "/task";
  DIR* d = ::opendir(task_dir.c_str());
  if (!d) {
    all_.clear();
    top_.clear();
    return;
  }
  std::map<int, Tracker> next;
  struct dirent* e;
  while ((e = ::readdir(d)) != nullptr) {
    const std::string name = e->d_name;
    if (name.empty() || name[0] < '0' || name[0] > '9') continue;
    const int tid = std::atoi(name.c_str());
    long ticks = 0;
    if (!read_ticks(tid, &ticks)) continue;
    auto it = all_.find(tid);
    Tracker t = it == all_.end() ? Tracker{} : it->second;
    if (!t.primed) {
      t.last_ticks = ticks;
      t.last_ms = now_ms;
      t.primed = true;
    }
    next[tid] = t;
  }
  ::closedir(d);
  all_.swap(next);

  // 按瞬时利用率挑最重的 8 条线程（fas-rs 的 top_threads 容量）
  std::vector<std::pair<double, int>> ranked;
  ranked.reserve(all_.size());
  for (const auto& kv : all_) ranked.emplace_back(kv.second.usage, kv.first);
  std::sort(ranked.begin(), ranked.end(),
            [](const std::pair<double, int>& a, const std::pair<double, int>& b) {
              return a.first > b.first;
            });
  const size_t keep = std::min<size_t>(8, ranked.size());
  top_.clear();
  for (size_t i = 0; i < keep; ++i) top_.push_back(ranked[i].second);
}

double ThreadUtilSampler::update(long now_ms) {
  if (pid_ <= 0) return -1.0;
  if (last_update_ms_ > 0 && now_ms - last_update_ms_ < 300) return last_util_;
  last_update_ms_ = now_ms;

  if (last_list_ms_ == 0 || now_ms - last_list_ms_ >= 1000) {
    last_list_ms_ = now_ms;
    refresh_thread_list(now_ms);
  }
  if (top_.empty()) return -1.0;

  double util_max = 0.0;
  bool got = false;
  for (int tid : top_) {
    long ticks = 0;
    if (!read_ticks(tid, &ticks)) continue;
    auto it = all_.find(tid);
    if (it == all_.end()) continue;
    Tracker& t = it->second;
    const long dt_ms = now_ms - t.last_ms;
    if (!t.primed) {
      t.last_ticks = ticks;
      t.last_ms = now_ms;
      t.primed = true;
      continue;
    }
    if (dt_ms <= 0) continue;
    const double elapsed_ticks = static_cast<double>(dt_ms) / 1000.0 * ticks_per_sec();
    const long slice = ticks - t.last_ticks;
    t.last_ticks = ticks;
    t.last_ms = now_ms;
    if (elapsed_ticks <= 0.0 || slice < 0) continue;
    t.usage = static_cast<double>(slice) / elapsed_ticks;
    if (t.usage >= util_max) {
      util_max = t.usage;
      hottest_tid_ = tid;
    }
    got = true;
  }
  if (!got) return last_util_;
  last_util_ = util_max;
  return util_max;
}

int ThreadUtilSampler::hottest_cpu() const {
  if (pid_ <= 0 || hottest_tid_ <= 0) return -1;
  std::string text;
  if (!read_text_file_local(stat_path(hottest_tid_), &text)) return -1;
  int cpu = -1;
  if (!parse_stat_cpu(text, &cpu)) return -1;
  return cpu >= 0 ? cpu : -1;
}

}  // namespace powerd
