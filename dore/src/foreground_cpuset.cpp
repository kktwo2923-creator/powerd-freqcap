#include "foreground_cpuset.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <dirent.h>

#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "mod_path.hpp"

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
  // Kin 261129 只接受 Android 应用命令行（包名含点且不含路径）。
  // 不剥离 '/'：/system/bin/foo 不能被误认成应用包名。
  const size_t nul = cmdline.find('\0');
  std::string argv0 = nul == std::string::npos ? cmdline : cmdline.substr(0, nul);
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
  // Match Kin PackageName.hpp: every dotted segment must begin with a letter.
  // This rejects ReadOnly packages and junk injected into topapp.txt.
  if (p.empty() || p.size() > 255) return false;
  bool at_segment_start = true;
  for (const char c : p) {
    if (c == '.') {
      if (at_segment_start) return false;
      at_segment_start = true;
      continue;
    }
    const bool letter =
        (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (!letter &&
        (at_segment_start || (c != '_' && !(c >= '0' && c <= '9')))) {
      return false;
    }
    at_segment_start = false;
  }
  return !at_segment_start;
}

std::string read_fresh_topapp(const std::string& path, long long wall_ms, long ttl_ms) {
  struct stat st {};
  size_t tries = 0;
  // Kin writes through FUSE; a rename can briefly expose an empty inode.
  // Retry a few times rather than rejecting a fresh report for one sample.
  while (::stat(path.c_str(), &st) != 0 && tries < 2) {
    ++tries;
    ::usleep(20000);
  }
  if (!S_ISREG(st.st_mode)) return {};
  const long long stamp_ms = static_cast<long long>(st.st_mtime) * 1000LL;
  if (stamp_ms <= 0 || wall_ms < stamp_ms || wall_ms - stamp_ms > ttl_ms) return {};
  std::ifstream f(path);
  std::string value;
  if (!f || !std::getline(f, value)) return {};
  while (!value.empty() && static_cast<unsigned char>(value.back()) <= ' ') value.pop_back();
  size_t begin = 0;
  while (begin < value.size() && static_cast<unsigned char>(value[begin]) <= ' ') ++begin;
  value = value.substr(begin);
  // 先剥 ":子进程" 再校验：App 端可能推 pkg:process，Kin 的校验会直接拒掉，
  // 这里宽松一点按主包名处理，避免整条推送被丢弃。
  value = strip_pkg_process_suffix(value);
  if (!valid_package_name(value)) return {};
  return value;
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
  const std::string* sources[2] = {&paths.procs, &paths.tasks};
  for (const std::string* src : sources) {
    if (src->empty()) continue;
    bool truncated = false;
    // Kin v1.1b 的语义：按 cgroup.procs 优先、tasks 兜底，取列表中最后一个
    // 合法 Android 应用包名。系统服务带路径或不含点，会自然被排除；输入法/桌面
    // 先返回给上层，再由 blacklist 规则决定是否回退 last_good，不能在这里猜多窗口。
    const std::string text = read_text_capped(*src, 65536, &truncated);
    if (truncated) {
      // 列表不完整时不能把部分结果当作 Kin 的“最后一个”，交给上层回退。
      r.ambiguous = true;
      return r;
    }
    if (text.empty()) continue;
    bool saw_valid = false;
    for (const int pid : parse_pids(text)) {
      const std::string cmd =
          read_text_limited(paths.proc_root + "/" + std::to_string(pid) + "/cmdline", 256);
      if (cmd.empty()) continue;
      const std::string name = proc_name(cmd);
      if (!valid_package_name(name)) continue;
      saw_valid = true;
      if (!want.empty() && name == want) r.want_found = true;
      if (foreground_blacklisted(name) || ignore.count(name) != 0) r.saw_black = true;
      r.best = name;  // 与 Kin Utils::getTopAppFast 一致：后面的合法包覆盖前面的
    }
    if (saw_valid) return r;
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
