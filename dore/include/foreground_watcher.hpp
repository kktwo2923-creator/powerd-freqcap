// 前台/窗口栈侦测（对齐 Scene N1 的 daemon 层窗口监测，不依赖无障碍服务）。
//
// Scene 的做法（REPORT §6）：
//   * 自己 dump 窗口栈，过滤 overlay / 输入法 / 分屏分割线 / 系统窗口；
//   * 竖屏取焦点窗口；横屏取面积 ≥ 半屏的最大窗口（规避小窗聊天误判）；
//   * freeform（小窗/PiP）可见 -> 立即停 FAS，别把"小窗挂机"当成"在玩游戏"；
//   * 桌面 / 安装器 / Magisk 之类默认忽略。
//
// dore 之前在前台检测里内联了一段 dumpsys 解析（main.cpp detect_foreground_full），
// 但它是"边解析边打分"，没法单测，也没有输入法/小窗/横屏这些规则。
// 这里拆成 parse（纯文本） + select（纯决策） + watcher（执行 dumpsys），
// 前两步可以完全离线单测。
#pragma once

#include "mod_path.hpp"

#include <set>
#include <string>
#include <vector>

namespace powerd {

// 一个窗口的最小属性集
struct WindowInfo {
  std::string pkg;         // 包名（"": 解不出来，例如系统窗口）
  std::string activity;    // 兼容字段，诊断用
  bool focused = false;    // 命中 mCurrentFocus
  bool focused_app = false;// 命中 mFocusedApp
  bool visible = false;    // 有 surface 且没被遮挡/隐藏
  bool obscured = false;   // mObscured=true
  bool is_ime = false;     // 输入法窗口（ty=INPUT_METHOD 或包名命中名单）
  bool freeform_flag = false;  // dump 里显式写了 freeform / pinned / PiP
  bool has_frame = false;
  int frame[4] = {0, 0, 0, 0};  // l, t, r, b
  long area() const {
    if (!has_frame) return 0;
    const long w = frame[2] - frame[0];
    const long h = frame[3] - frame[1];
    return (w > 0 && h > 0) ? w * h : 0;
  }
};

struct ForegroundResult {
  std::string package;             // 选出的前台包名（"" = 没有可用候选）
  bool freeform_visible = false;   // 屏幕上有小窗（Scene：立即停 FAS）
  bool ime_visible = false;
  bool landscape = false;
  bool focused_used = false;       // 是否用了"焦点优先"规则（诊断用）
  int screen_w = 0;
  int screen_h = 0;
  std::set<std::string> freeform_pkgs;     // 可见且被判为小窗/PiP 的归一化包名
  std::set<std::string> fullscreen_pkgs;   // 进入候选的非小窗归一化包名
  // 当且仅当归一化后的 pkg 属于小窗集合且不属于全屏集合
  bool is_pkg_only_freeform(const std::string& pkg) const {
    const std::string n = strip_pkg_process_suffix(pkg);
    return !n.empty() && freeform_pkgs.count(n) != 0 && fullscreen_pkgs.count(n) == 0;
  }
};

// 从一行里抠包名（u0 com.pkg/.Act / com.pkg/com.pkg.Act）
std::string parse_pkg_token(const std::string& line);

// 纯解析：把 dumpsys window 的文本切成窗口列表（不执行任何命令）
std::vector<WindowInfo> parse_windows_dump(const std::string& text);

// 纯决策：按 Scene 的规则挑前台包，并标记"有小窗/有输入法"
//   min_area_pct      : 小于该面积占比的窗口按"小窗"处理（默认 35%，兼容 40/60 分屏）
//   landscape_min_pct : 横屏下只有面积 ≥ 该占比的窗口才参与竞争（默认 50%）
ForegroundResult select_foreground(std::vector<WindowInfo> windows, int screen_w,
                                   int screen_h, const std::set<std::string>& ignore_pkgs,
                                   const std::set<std::string>& ime_pkgs,
                                   int min_area_pct = 35, int landscape_min_pct = 50);

// 包名/包名前缀列表解析（空格或逗号分隔）
std::set<std::string> parse_pkg_set(const std::string& text);

// 常见输入法包名（FG_IME_PKGS 可追加）
std::set<std::string> default_ime_packages();

// 真正跑 dumpsys 的探针。refresh() 返回 false 表示这次没拿到（命令失败/超时），
// 调用方应沿用上一次的 result()。
class ForegroundWatcher {
 public:
  void set_ignore(std::set<std::string> p) { ignore_ = std::move(p); }
  void set_ime(std::set<std::string> p) { ime_ = std::move(p); }
  void set_area_pct(int v) { min_area_pct_ = v; }
  void set_landscape_pct(int v) { landscape_min_pct_ = v; }

  // dumpsys_path / wm_path 可注入（测试/移植用）
  bool refresh(const std::string& dumpsys_cmd = "/system/bin/timeout 2 /system/bin/dumpsys window",
               const std::string& wm_cmd = "/system/bin/wm size");

  const ForegroundResult& result() const { return result_; }
  // 上一次成功解析出的完整窗口列表：调用方可以复用它做「可见窗口里有没有游戏」，
  // 不必再 fork 一次 dumpsys window（一趟几百 ms + 一次 system_server 事务）。
  const std::vector<WindowInfo>& windows() const { return windows_; }
  // 上一次成功探测的屏幕尺寸（0 = 未知）
  int screen_w() const { return screen_w_; }
  int screen_h() const { return screen_h_; }

 private:
  std::vector<WindowInfo> windows_;
  bool refresh_screen_size(const std::string& wm_cmd);
  std::set<std::string> ignore_, ime_;
  int min_area_pct_ = 35;
  int landscape_min_pct_ = 50;
  int screen_w_ = 0, screen_h_ = 0;
  long size_stamp_ = 0;
  ForegroundResult result_;
};

}  // namespace powerd
