#include "baseline_init.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

#include "logger.hpp"
#include "sampler.hpp"

namespace powerd {
namespace {

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool write_text_node(const std::string& path, const std::string& v) {
  std::ofstream f(path, std::ios::trunc);
  if (!f) return false;
  f << v;
  if (v.empty() || v.back() != '\n') f << '\n';
  f.flush();
  return static_cast<bool>(f);
}

}  // namespace

std::vector<BaselineEntry> parse_baseline_text(const std::string& text) {
  std::vector<BaselineEntry> out;
  bool in_section = false;      // 当前是否在 [BASELINE_INIT] 段
  bool any_section = false;     // 文件里出现过任何段头（之后段外条目都不算）
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    std::string s = line;
    // 去掉行尾 \r 与 #/; 注释（值里一般不带这些字符）
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
    const size_t hash = s.find('#');
    if (hash != std::string::npos) s = s.substr(0, hash);
    const size_t semi = s.find(';');
    if (semi != std::string::npos) s = s.substr(0, semi);
    s = trim(s);
    if (s.empty()) continue;

    if (s.front() == '[') {
      const size_t rb = s.find(']');
      const std::string name = lower(trim(s.substr(1, rb == std::string::npos ? std::string::npos : rb - 1)));
      any_section = true;
      in_section = (name == "baseline_init" || name == "baseline-init" || name == "baseline");
      continue;
    }

    const size_t eq = s.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = trim(s.substr(0, eq));
    const std::string val = trim(s.substr(eq + 1));
    if (key.empty()) continue;
    // 只有段内的"路径键"才算；段外/非路径键（EXT_SCH_LOG 之类）忽略
    if (key.front() != '/') continue;
    // 文件里出现过段头时，只有 BASELINE_INIT 段内的路径才算
    if (any_section && !in_section) continue;
    out.push_back({key, val});
  }
  return out;
}

std::vector<BaselineEntry> load_baseline_file(const std::string& path) {
  std::ifstream in(path);
  if (!in) return {};
  std::ostringstream ss;
  ss << in.rdbuf();
  return parse_baseline_text(ss.str());
}

bool baseline_path_allowed(const std::string& path, bool allow_sys) {
  if (path.rfind("/proc/sys/", 0) == 0) return true;
  if (allow_sys && path.rfind("/sys/", 0) == 0) return true;
  return false;
}

BaselineResult apply_baseline(const std::vector<BaselineEntry>& entries,
                              const BaselineOptions& opt) {
  BaselineResult r;
  for (const auto& e : entries) {
    if (!baseline_path_allowed(e.path, opt.allow_sys)) {
      ++r.skipped;
      Logger::instance().warn("BASELINE_INIT 拒绝写入（不在 /proc/sys 白名单）: " + e.path);
      continue;
    }
    const std::string real = opt.root + e.path;
    if (opt.dry_run) {
      Logger::instance().info("dry-run: BASELINE_INIT " + e.path + " = " + e.value);
      r.saved.emplace_back(e.path, "");
      ++r.applied;
      continue;
    }
    const std::string old = read_text_file(real, "");
    if (!write_text_node(real, e.value)) {
      ++r.failed;
      Logger::instance().warn("BASELINE_INIT 写入失败: " + e.path);
      continue;
    }
    r.saved.emplace_back(e.path, trim(old));
    ++r.applied;
  }
  if (r.applied > 0) {
    Logger::instance().info("BASELINE_INIT 已写入 " + std::to_string(r.applied) + " 项" +
                            (r.failed > 0 ? "（失败 " + std::to_string(r.failed) + "）" : "") +
                            (r.skipped > 0 ? "（跳过 " + std::to_string(r.skipped) + "）" : ""));
  }
  return r;
}

BaselineResult restore_baseline(const BaselineResult& applied, const BaselineOptions& opt) {
  BaselineResult r;
  for (const auto& kv : applied.saved) {
    if (!baseline_path_allowed(kv.first, opt.allow_sys)) continue;
    const std::string real = opt.root + kv.first;
    if (opt.dry_run) {
      Logger::instance().info("dry-run: 还原 " + kv.first + " -> " + kv.second);
      ++r.applied;
      continue;
    }
    if (kv.second.empty()) {
      ++r.skipped;   // 原来读不到：没法还原，不瞎写
      continue;
    }
    if (write_text_node(real, kv.second)) {
      ++r.applied;
    } else {
      ++r.failed;
      Logger::instance().warn("BASELINE_INIT 还原失败: " + kv.first);
    }
  }
  if (r.applied > 0) {
    Logger::instance().info("BASELINE_INIT 已还原 " + std::to_string(r.applied) + " 项");
  }
  return r;
}

}  // namespace powerd
