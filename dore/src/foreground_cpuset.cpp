#include "foreground_cpuset.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <dirent.h>

#include <fstream>
#include <string>
#include <vector>

namespace powerd {
namespace {

std::string read_text_limited(const std::string& path, size_t cap) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::string s(cap, '\0');
  f.read(&s[0], static_cast<std::streamsize>(cap));
  s.resize(static_cast<size_t>(f.gcount()));
  return s;
}

// 同 read_text_limited，但报告是否因 cap 被截断。
// cpuset 列表被截断意味着后面可能还有前台应用，不能把已读到的部分当成完整候选集。
std::string read_text_capped(const std::string& path, size_t cap, bool* truncated) {
  if (truncated != nullptr) *truncated = false;
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::string s(cap, '\0');
  f.read(&s[0], static_cast<std::streamsize>(cap));
  const size_t got = static_cast<size_t>(f.gcount());
  s.resize(got);
  if (truncated != nullptr && got == cap) {
    char extra = 0;
    if (f.get(extra)) *truncated = true;
  }
  return s;
}

// cmdline 首段 → 进程名；剥路径前缀与 :子进程后缀。
std::string proc_name(const std::string& cmdline) {
  const size_t nul = cmdline.find('\0');
  std::string argv0 = nul == std::string::npos ? cmdline : cmdline.substr(0, nul);
  const size_t slash = argv0.find_last_of('/');
  if (slash != std::string::npos) argv0 = argv0.substr(slash + 1);
  const size_t colon = argv0.find(':');
  if (colon != std::string::npos) argv0 = argv0.substr(0, colon);
  return argv0;
}

std::vector<int> parse_pids(const std::string& text) {
  std::vector<int> out;
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && !std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
    const size_t j = i;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
    if (i > j) {
      const long v = std::strtol(text.substr(j, i - j).c_str(), nullptr, 10);
      if (v > 0 && v < 4194304) out.push_back(static_cast<int>(v));
    }
  }
  return out;
}

}  // namespace

bool valid_package_name(std::string_view p) {
  if (p.empty() || p.size() > 255) return false;
  bool dot = false;
  for (const char c : p) {
    if (c == '.') {
      dot = true;
    } else if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) {
      return false;
    }
  }
  return dot;
}

bool foreground_blacklisted(std::string_view p) {
  if (p.empty()) return true;
  static const char* kExact[] = {
      "com.android.systemui",
      "com.android.inputmethod.latin",
      "com.google.android.inputmethod.latin",
      "com.android.phone",
      "com.miui.home",
      "com.oppo.launcher",
      "com.android.launcher3",
      "com.google.android.apps.nexuslauncher",
      "com.bbk.launcher2",
      "com.huawei.android.launcher",
      "com.sec.android.app.launcher",
      "com.coloros.launcher",
      "com.realme.launcher",
  };
  for (const char* e : kExact) {
    if (p == e) return true;
  }
  auto has = [p](const char* needle) { return p.find(needle) != std::string_view::npos; };
  if (has("launcher")) return true;       // 各种桌面
  if (has("inputmethod")) return true;
  if (has("input_")) return true;         // com.baidu.input_huawei 这类
  if (has("accessibility")) return true;  // 无障碍服务常驻 top-app
  if (has("ttsengine")) return true;
  return false;
}

TopAppScan scan_top_app(const CpusetPaths& paths, const std::set<std::string>& ignore,
                        const std::string& want) {
  TopAppScan r;
  std::set<std::string> candidates;
  const std::string* sources[2] = {&paths.procs, &paths.tasks};
  for (const std::string* src : sources) {
    if (src->empty()) continue;
    bool truncated = false;
    // 64KB 足够容纳数千个 PID；真被截断说明列表异常大，截断处可能正是前台应用，
    // 此时不能把已读到的部分当唯一候选（会误判），标记 ambiguous 交给上层回落。
    const std::string text = read_text_capped(*src, 65536, &truncated);
    if (truncated) {
      r.ambiguous = true;
      break;
    }
    if (text.empty()) continue;
    for (const int pid : parse_pids(text)) {
      const std::string cmd =
          read_text_limited(paths.proc_root + "/" + std::to_string(pid) + "/cmdline", 256);
      if (cmd.empty()) continue;
      const std::string name = proc_name(cmd);
      if (!valid_package_name(name)) continue;
      if (!want.empty() && name == want) r.want_found = true;
      if (foreground_blacklisted(name) || ignore.count(name) != 0) {
        r.saw_black = true;
        continue;
      }
      candidates.insert(name);   // 去重：同一应用的 :子进程只算一个候选
    }
    if (!candidates.empty()) break;  // cgroup.procs 有结果就不再看 tasks
  }
  if (candidates.size() == 1) {
    r.best = *candidates.begin();
  } else if (candidates.size() > 1) {
    // 多个不同包同时在 top-app：分屏 / 小窗 / 应用切换过渡。
    // 旧实现按 PID 文件顺序取「最后一个」，等于随机猜 —— 游戏被误判成普通应用
    // 会错过接管，普通应用被误判成游戏会一直解锁频率。这里只承认确定的情况：
    //   * want（当前跟踪的游戏）仍在 top-app → 说明游戏可见（可能带小窗），取 want；
    //   * 否则标记 ambiguous，由上层回落 last_good / 推送 / dumpsys，不猜。
    if (!want.empty() && candidates.count(want) != 0) {
      r.best = want;
    } else {
      r.ambiguous = true;
    }
  }
  return r;
}

bool package_running(std::string_view pkg, const std::string& proc_root) {
  if (pkg.empty()) return false;
  DIR* d = ::opendir(proc_root.c_str());
  if (d == nullptr) return false;
  bool found = false;
  struct dirent* e = nullptr;
  while (!found && (e = ::readdir(d)) != nullptr) {
    if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
    const std::string cmd =
        read_text_limited(proc_root + "/" + e->d_name + "/cmdline", 256);
    if (cmd.empty()) continue;
    if (proc_name(cmd) == pkg) found = true;
  }
  ::closedir(d);
  return found;
}

bool PresenceCache::alive(std::string_view pkg, const std::string& proc_root, long now_ms,
                           long ttl_ms) {
  if (pkg.empty()) return false;
  if (ready_ && pkg_ == pkg && now_ms - at_ms_ >= 0 && now_ms - at_ms_ < ttl_ms) return val_;
  val_ = package_running(pkg, proc_root);
  pkg_.assign(pkg.data(), pkg.size());
  ready_ = true;
  at_ms_ = now_ms;
  return val_;
}

void PresenceCache::invalidate() {
  pkg_.clear();
  val_ = false;
  ready_ = false;
  at_ms_ = 0;
}

bool TopAppCache::get(const CpusetPaths& paths, const std::set<std::string>& ignore,
                      long now_ms, long ttl_ms, std::string* out, bool* saw_black,
                      bool* ambiguous, const std::string& want) {
  if (ready_ && now_ms - at_ms_ >= 0 && now_ms - at_ms_ < ttl_ms) {
    if (out != nullptr) *out = pkg_;
    if (saw_black != nullptr) *saw_black = saw_black_;
    if (ambiguous != nullptr) *ambiguous = ambiguous_;
    return !pkg_.empty();
  }
  const TopAppScan s = scan_top_app(paths, ignore, want);
  ready_ = true;
  at_ms_ = now_ms;
  pkg_ = s.best;
  saw_black_ = s.saw_black;
  ambiguous_ = s.ambiguous;
  if (out != nullptr) *out = pkg_;
  if (saw_black != nullptr) *saw_black = saw_black_;
  if (ambiguous != nullptr) *ambiguous = ambiguous_;
  return !pkg_.empty();
}

void TopAppCache::invalidate() {
  ready_ = false;
  at_ms_ = 0;
  pkg_.clear();
  saw_black_ = false;
  ambiguous_ = false;
}

}  // namespace powerd
