#include "soc_profile.hpp"
#include "platform_adapters.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace powerd {
namespace {

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::string strip_comment(const std::string& s) {
  // 只处理行内的 # 注释（我们的 profile 里字符串不含 #）
  const auto pos = s.find('#');
  return trim(pos == std::string::npos ? s : s.substr(0, pos));
}

std::string unquote(const std::string& s) {
  if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
    return s.substr(1, s.size() - 2);
  }
  return s;
}

long to_long(const std::string& v, long def = 0) {
  const std::string t = unquote(trim(v));
  if (t.empty()) return def;
  char* end = nullptr;
  const long r = std::strtol(t.c_str(), &end, 10);
  if (end == t.c_str()) return def;
  return r;
}

std::vector<std::string> parse_list(const std::string& v) {
  std::vector<std::string> out;
  std::string t = unquote(trim(v));
  if (t.size() >= 2 && t.front() == '[' && t.back() == ']') t = t.substr(1, t.size() - 2);
  std::stringstream ss(t);
  std::string item;
  while (std::getline(ss, item, ',')) {
    const std::string x = unquote(trim(item));
    if (!x.empty()) out.push_back(x);
  }
  return out;
}

bool lowercase_contains(const std::string& hay, const std::string& needle) {
  auto low = [](std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  return low(hay).find(low(needle)) != std::string::npos;
}

}  // namespace

std::string detect_soc_key() {
  auto prop = [](const char* k) {
    std::string out;
    std::string cmd = std::string("/system/bin/getprop ") + k;
    FILE* f = shell_popen(cmd.c_str());
    if (f) {
      char buf[128];
      if (fgets(buf, sizeof(buf), f)) out = buf;
      shell_pclose(f);
    }
    return trim(out);
  };
  const std::string a = prop("ro.board.platform");
  const std::string b = prop("ro.soc.model");
  const std::string c = prop("ro.hardware");
  std::string key = a;
  for (const std::string& p : {b, c}) {
    if (p.empty()) continue;
    if (!key.empty()) key += " ";
    key += p;
  }
  return key;
}

SocProfile load_profile_file(const std::string& path) {
  SocProfile prof;
  std::ifstream f(path);
  if (!f) return prof;
  prof.source = path;
  const auto slash = path.find_last_of('/');
  if (slash != std::string::npos) {
    std::string base = path.substr(slash + 1);
    const auto dot = base.find_last_of('.');
    if (dot != std::string::npos) base = base.substr(0, dot);
    prof.soc = base;
  }

  std::string section;  // "" | "soc" | "policy.policyN"
  std::string line;
  while (std::getline(f, line)) {
    const std::string l = strip_comment(line);
    if (l.empty()) continue;
    if (l.front() == '[') {
      const auto end = l.find(']');
      section = end == std::string::npos ? std::string() : trim(l.substr(1, end - 1));
      if (section.rfind("policy.", 0) == 0) {
        const std::string pol = section.substr(7);
        prof.policies[pol].policy = pol;
      }
      continue;
    }
    const auto eq = l.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = trim(l.substr(0, eq));
    const std::string val = trim(l.substr(eq + 1));
    if (section == "soc" || section == "info") {
      if (key == "soc") {
        prof.soc = unquote(val);
      } else if (key == "aliases" || key == "alias") {
        for (const auto& a : parse_list(val)) prof.aliases.push_back(a);
      }
      continue;
    }
    // [cluster.N] / [cluster.little|mid|prime]：按簇角色给百分比档
    if (section.rfind("cluster.", 0) == 0) {
      const std::string role = section.substr(8);
      ClusterBand* band = nullptr;
      if (role == "little" || role == "small") band = &prof.band_little;
      else if (role == "mid" || role == "middle") band = &prof.band_mid;
      else if (role == "prime" || role == "big" || role == "last") band = &prof.band_prime;
      else {
        int idx = -1;
        try { idx = std::stoi(role); } catch (...) { idx = -1; }
        if (idx >= 0) band = &prof.bands[idx];
      }
      if (band == nullptr) continue;
      if (key == "soft_limit_pct" || key == "ceil_pct") {
        band->soft_limit_pct = static_cast<int>(to_long(val, 0));
      } else if (key == "floor_pct" || key == "min_pct") {
        band->floor_pct = static_cast<int>(to_long(val, 0));
      }
      continue;
    }
    if (section.rfind("policy.", 0) != 0) continue;
    PolicyProfile& pp = prof.policies[section.substr(7)];
    pp.policy = section.substr(7);
    if (key == "soft_limit" || key == "cset_soft_limit") {
      pp.soft_limit = to_long(val, 0);
    } else if (key == "floor" || key == "min_freq" || key == "sweet_min") {
      // 每簇下限（如 XL 的 1747200）：只抬不压，写入前向上取整到可用频点
      pp.floor = to_long(val, 0);
    } else if (key == "target_loads") {
      pp.target_loads = unquote(val);
    } else if (key == "hispeed_freq") {
      pp.hispeed_freq = to_long(val, -1);
    } else if (key == "up_rate_limit_us") {
      pp.up_rate_limit_us = to_long(val, -1);
    } else if (key == "down_rate_limit_us") {
      pp.down_rate_limit_us = to_long(val, -1);
    } else if (key == "hispeed_load") {
      pp.hispeed_load = to_long(val, -1);
    } else if (key == "hispeed_cond_freq") {
      pp.hispeed_cond_freq = to_long(val, -1);
    } else if (key == "pl" || key == "prediction") {
      pp.pl = to_long(val, -1);
    } else if (key == "rtg_boost_freq") {
      pp.rtg_boost_freq = to_long(val, -1);
    } else if (key == "boost") {
      pp.boost = unquote(val);
    }
  }
  prof.loaded = true;
  return prof;
}

const ClusterBand* band_for(const SocProfile& prof, int idx, int total) {
  if (total <= 0 || idx < 0 || idx >= total) return nullptr;
  if (idx == 0 && prof.band_little.set()) return &prof.band_little;
  if (idx == total - 1 && prof.band_prime.set()) return &prof.band_prime;
  if (idx > 0 && idx < total - 1 && prof.band_mid.set()) return &prof.band_mid;
  const auto it = prof.bands.find(idx);
  if (it != prof.bands.end() && it->second.set()) return &it->second;
  // 只写了 [cluster.mid] 时，中间簇都吃它；只有两个簇时也用 mid 兜底
  if (prof.band_mid.set() && idx != 0 && idx != total - 1) return &prof.band_mid;
  return nullptr;
}

SocProfile load_profile_for_soc(const std::string& dir, const std::string& soc_key) {
  // 1) 直接按 <SoC>.toml 找（ro.board.platform 是 canoe 这类代号的机型靠 aliases 命中）
  for (const std::string& cand : {soc_key, soc_key.substr(0, soc_key.find(' '))}) {
    if (cand.empty()) continue;
    const std::string p = dir + "/" + cand + ".toml";
    struct stat st {};
    if (::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      SocProfile prof = load_profile_file(p);
      if (prof.loaded) return prof;
    }
  }
  // 2) 扫描目录，用 aliases 匹配
  DIR* d = opendir(dir.c_str());
  if (!d) return SocProfile{};
  struct dirent* e;
  while ((e = readdir(d)) != nullptr) {
    const std::string name = e->d_name;
    if (name.size() < 5 || name.substr(name.size() - 5) != ".toml") continue;
    SocProfile prof = load_profile_file(dir + "/" + name);
    if (!prof.loaded) continue;
    bool hit = false;
    for (const auto& a : prof.aliases) {
      if (!a.empty() && lowercase_contains(soc_key, a)) { hit = true; break; }
    }
    if (!hit && !prof.soc.empty() && lowercase_contains(soc_key, prof.soc)) hit = true;
    if (hit) {
      closedir(d);
      return prof;
    }
  }
  closedir(d);
  // 3) 兜底：profiles/default.toml（通用百分比档，不绑具体 SoC）
  {
    const std::string p = dir + "/default.toml";
    struct stat st {};
    if (::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      SocProfile prof = load_profile_file(p);
      if (prof.loaded) return prof;
    }
  }
  return SocProfile{};
}

}  // namespace powerd
