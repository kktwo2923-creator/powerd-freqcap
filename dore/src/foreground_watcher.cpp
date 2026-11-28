#include "foreground_watcher.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sstream>

#include "logger.hpp"
#include "platform_adapters.hpp"

namespace powerd {
namespace {

void lower_inplace(std::string* s) {
  for (char& c : *s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool contains_ci(const std::string& hay, const char* needle) {
  std::string h = hay, n = needle;
  lower_inplace(&h);
  lower_inplace(&n);
  return h.find(n) != std::string::npos;
}

// 取 key= 之后到空白/右括号为止的值（dumpsys 一行里到处都是这种片段）
std::string value_after(const std::string& line, const std::string& key) {
  const size_t pos = line.find(key);
  if (pos == std::string::npos) return "";
  size_t b = pos + key.size();
  while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
  size_t e = b;
  while (e < line.size()) {
    const char c = line[e];
    if (std::isspace(static_cast<unsigned char>(c)) || c == '}' || c == ']' || c == ')' ||
        c == ',') {
      break;
    }
    ++e;
  }
  return line.substr(b, e - b);
}

long now_s() { return static_cast<long>(::time(nullptr)); }

}  // namespace

std::string parse_pkg_token(const std::string& line) {
  // mCurrentFocus=Window{8b1b77a u0 com.pkg/com.pkg.Act}
  // mFocusedApp=ActivityRecord{... u0 com.pkg/.Act t12}
  size_t best = std::string::npos;
  for (size_t i = 0; i < line.size(); ++i) {
    if (line[i] != '/') continue;
    size_t j = i;
    while (j > 0) {
      const char c = line[j - 1];
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
          c == '.' || c == '_' || c == ':') {
        --j;
      } else {
        break;
      }
    }
    const std::string pkg = line.substr(j, i - j);
    if (pkg.find('.') != std::string::npos && pkg.size() > 3) best = j;
  }
  if (best == std::string::npos) return "";
  std::string out;
  size_t k = best;
  while (k < line.size()) {
    const char c = line[k];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '.' || c == '_' || c == ':') {
      out += c;
      ++k;
    } else {
      break;
    }
  }
  return out;
}

std::set<std::string> parse_pkg_set(const std::string& text) {
  std::set<std::string> out;
  std::string cur;
  auto flush = [&]() {
    if (!cur.empty()) {
      out.insert(cur);
      cur.clear();
    }
  };
  for (char c : text) {
    if (c == ' ' || c == ',' || c == ';' || c == '\t' || c == '\r' || c == '\n') flush();
    else cur += c;
  }
  flush();
  return out;
}

std::set<std::string> default_ime_packages() {
  // 只列常见的：判断输入法主用 ty=INPUT_METHOD，名单是兜底
  return {
      "com.android.inputmethod.latin",
      "com.google.android.inputmethod.latin",
      "com.sohu.inputmethod.sogou",
      "com.sohu.inputmethod.sogouoem",
      "com.baidu.input",
      "com.baidu.input_mi",
      "com.baidu.input_huawei",
      "com.iflytek.inputmethod",
      "com.samsung.android.honeyboard",
      "com.oppo.engineermode.input",
      "com.coloros.inputmethod",
      "com.tencent.wetype",
      "com.miui.inputmethod",
      "com.huawei.inputmethod",
  };
}

std::vector<WindowInfo> parse_windows_dump(const std::string& text) {
  std::vector<WindowInfo> out;
  WindowInfo cur;
  bool in_window = false;

  auto flush = [&]() {
    if (!in_window) return;
    // 没有包名但确实是输入法窗口（系统输入法常见）也要保留，供 ime_visible 判断
    if (!cur.pkg.empty() || cur.is_ime) out.push_back(cur);
    cur = WindowInfo{};
    in_window = false;
  };

  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (line.find("Window #") != std::string::npos) {
      flush();
      in_window = true;
      const std::string pkg = parse_pkg_token(line);
      if (!pkg.empty()) cur.pkg = pkg;
      continue;
    }
    if (!in_window) {
      // mCurrentFocus / mFocusedApp 在窗口块之外，单独记成"焦点包名"
      if (line.find("mCurrentFocus=") != std::string::npos) {
        const std::string pkg = parse_pkg_token(line);
        if (!pkg.empty()) {
          WindowInfo f;
          f.pkg = pkg;
          f.focused = true;
          f.visible = true;
          out.push_back(f);
        }
      } else if (line.find("mFocusedApp=") != std::string::npos) {
        const std::string pkg = parse_pkg_token(line);
        if (!pkg.empty()) {
          WindowInfo f;
          f.pkg = pkg;
          f.focused_app = true;
          f.visible = true;
          out.push_back(f);
        }
      }
      continue;
    }

    if (cur.pkg.empty() && line.find("package=") != std::string::npos) {
      const std::string v = value_after(line, "package=");
      if (!v.empty()) cur.pkg = v;
    }
    // 焦点：有的 ROM 会在窗口块里写 mCurrentFocus / mHasFocus
    if (line.find("mCurrentFocus=") != std::string::npos ||
        line.find("mObtainsFocus=true") != std::string::npos ||
        line.find("mHasFocus=true") != std::string::npos) {
      cur.focused = true;
    }

    // 窗口类型：输入法 / 系统面板
    if (line.find("ty=INPUT_METHOD") != std::string::npos ||
        line.find("TYPE_INPUT_METHOD") != std::string::npos) {
      cur.is_ime = true;
    }
    // 小窗：显式窗口模式或 PiP 标记
    if (contains_ci(line, "mWindowMode=freeform") || contains_ci(line, "mWindowMode=pinned") ||
        contains_ci(line, "WINDOWING_MODE_FREEFORM") ||
        contains_ci(line, "WINDOWING_MODE_PINNED") || contains_ci(line, "isInPipMode=true")) {
      cur.freeform_flag = true;
    }

    // 可见性：mViewVisibility=0x0 是最直接的判据，但不少 ROM 的 dumpsys 只打
    // mSurfaceShown=true / isOnScreen=true（甚至只有 mHasSurface=true），
    // 只认 mViewVisibility 会让这些机型永远"没有前台应用"。
    if (line.find("mViewVisibility=0x0") != std::string::npos ||
        line.find("mSurfaceShown=true") != std::string::npos ||
        line.find("isOnScreen=true") != std::string::npos) {
      cur.visible = true;
    }
    if (line.find("mObscured=true") != std::string::npos) cur.obscured = true;
    if (line.find("isVisible=false") != std::string::npos ||
        line.find("isOnScreen=false") != std::string::npos ||
        line.find("mViewVisibility=0x8") != std::string::npos) {
      cur.visible = false;
    }
    if (line.find("mObscured=false") != std::string::npos) cur.obscured = false;

    if (line.find("Frames:") != std::string::npos) {
      const size_t fpos = line.find("display=[");
      const size_t q = fpos == std::string::npos ? line.find("frame=[") : fpos;
      if (q != std::string::npos &&
          std::sscanf(line.c_str() + q, "%*[^[][%d,%d][%d,%d]", &cur.frame[0], &cur.frame[1],
                      &cur.frame[2], &cur.frame[3]) == 4) {
        cur.has_frame = true;
      }
    }
  }
  flush();
  return out;
}

ForegroundResult select_foreground(std::vector<WindowInfo> windows, int screen_w, int screen_h,
                                   const std::set<std::string>& ignore_pkgs,
                                   const std::set<std::string>& ime_pkgs, int min_area_pct,
                                   int landscape_min_pct) {
  ForegroundResult r;
  r.screen_w = screen_w;
  r.screen_h = screen_h;
  r.landscape = screen_w > 0 && screen_h > 0 && screen_w > screen_h;
  const long screen_area = static_cast<long>(screen_w) * screen_h;
  const int small_pct = std::max(0, std::min(100, min_area_pct));
  const int land_pct = std::max(0, std::min(100, landscape_min_pct));

  // 1) 分类：输入法 / 小窗 / 系统窗口（匹配与集合一律用剥离 ':' 后的包名）
  for (auto& w : windows) {
    if (w.pkg.empty()) continue;
    const std::string np = strip_pkg_process_suffix(w.pkg);
    if (!w.is_ime && (ime_pkgs.count(np) != 0 || ime_pkgs.count(w.pkg) != 0 ||
                      contains_ci(np, "inputmethod"))) {
      w.is_ime = true;
    }
    if (w.is_ime) {
      r.ime_visible = true;
      continue;
    }
    if (ignore_pkgs.count(np) != 0 || ignore_pkgs.count(w.pkg) != 0) continue;
    const bool system_pkg = (np == "android" || np == "com.android.systemui");
    if (system_pkg) continue;
    // 小窗：显式标记，或几何明显小于屏幕（输入法/系统窗口已排除在外）
    const bool small = w.visible && w.has_frame && screen_area > 0 &&
                       w.area() * 100 < screen_area * small_pct;
    if (w.freeform_flag || small) {
      if (w.visible) {
        r.freeform_visible = true;
        if (!np.empty()) r.freeform_pkgs.insert(np);
      }
      w.freeform_flag = true;   // 标记后不参与前台竞争
    }
  }

  // 2) 候选：可见、未被遮挡、不是小窗/输入法/系统窗口
  std::vector<const WindowInfo*> cands;
  for (const auto& w : windows) {
    if (w.pkg.empty() || w.is_ime || w.freeform_flag) continue;
    const std::string np = strip_pkg_process_suffix(w.pkg);
    if (ignore_pkgs.count(np) != 0 || ignore_pkgs.count(w.pkg) != 0) continue;
    if (np == "android" || np == "com.android.systemui") continue;
    if (!w.visible || w.obscured) continue;
    if (w.has_frame && screen_area > 0 && w.area() * 100 < screen_area * land_pct) {
      // 面积不够半屏：横屏下直接淘汰；竖屏下也先排除（它已经被判成小窗）
      if (r.landscape) continue;
    }
    cands.push_back(&w);
    if (!np.empty()) r.fullscreen_pkgs.insert(np);
  }
  if (cands.empty()) return r;

  // 3) 先看焦点（mCurrentFocus 优先于 mFocusedApp）
  const WindowInfo* best = nullptr;
  for (const WindowInfo* w : cands) {
    if (!w->focused) continue;
    if (!best || (!best->focused && w->focused)) best = w;
  }
  if (best) r.focused_used = true;
  if (!best) {
    for (const WindowInfo* w : cands) {
      if (!w->focused_app) continue;
      if (!best) best = w;
    }
  }
  // 4) 焦点窗口不可用（例如只有 mFocusedApp 指向的旧窗口）时，取面积最大的
  if (!best || (best->has_frame && screen_area > 0 && best->area() * 100 < screen_area * land_pct)) {
    for (const WindowInfo* w : cands) {
      if (!best) { best = w; continue; }
      if (w->area() > best->area()) best = w;
    }
    if (best) r.focused_used = false;
  }
  if (best) r.package = strip_pkg_process_suffix(best->pkg);
  return r;
}

bool ForegroundWatcher::refresh_screen_size(const std::string& wm_cmd) {
  const long now = now_s();
  if (screen_w_ > 0 && screen_h_ > 0 && now - size_stamp_ <= 60) return true;
  std::FILE* f = shell_popen(wm_cmd + " 2>/dev/null");
  if (!f) return screen_w_ > 0;
  char buf[256];
  int w = 0, h = 0;
  while (std::fgets(buf, sizeof(buf), f)) {
    int tw = 0, th = 0;
    if (std::sscanf(buf, "Physical size: %dx%d", &tw, &th) == 2 ||
        std::sscanf(buf, "Override size: %dx%d", &tw, &th) == 2) {
      if (tw > 0 && th > 0) { w = tw; h = th; }
    }
  }
  shell_pclose(f);
  if (w > 0 && h > 0) {
    screen_w_ = w;
    screen_h_ = h;
    size_stamp_ = now;
    return true;
  }
  return screen_w_ > 0;
}

bool ForegroundWatcher::refresh(const std::string& dumpsys_cmd, const std::string& wm_cmd) {
  refresh_screen_size(wm_cmd);
  std::FILE* p = shell_popen(dumpsys_cmd + " 2>/dev/null");
  if (!p) return false;
  std::string all;
  char buf[1024];
  while (std::fgets(buf, sizeof(buf), p)) {
    all += buf;
    if (all.size() > 4 * 1024 * 1024) break;   // 防御：dumpsys 偶发巨量输出
  }
  shell_pclose(p);
  if (all.empty()) return false;
  auto windows = parse_windows_dump(all);
  if (windows.empty()) return false;
  result_ = select_foreground(windows, screen_w_, screen_h_, ignore_, ime_, min_area_pct_,
                              landscape_min_pct_);
  windows_ = std::move(windows);   // 供「可见游戏窗口」兜底复用，省一次 dumpsys
  return true;
}

}  // namespace powerd
