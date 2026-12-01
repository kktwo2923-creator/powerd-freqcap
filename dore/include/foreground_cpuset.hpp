// 前台检测 v2（对齐 Kin v1.1b / 261129）：不 fork 的 cpuset 快路径 + 进程存活。
//
// 背景：powerd 旧路径是 ForegroundWatcher → `dumpsys window`（Scene N1 式窗口栈）。
// Kin v1.1b 的实测结论是守护进程内必须禁止 dumpsys —— 游戏全屏时 WindowManager
// 的 binder 会进 D 态，timeout 打不断、pclose 也回收不了，会把主循环永久堵死。
// 这里补上不依赖 dumpsys 的两层来源（推送文件 run/app_state 由 main.cpp 处理，
// 优先级更高）：
//   ① top-app cpuset 直读：cgroup.procs → tasks → /proc/<pid>/cmdline
//   ② 进程存活：扫 /proc/<pid>/cmdline（主进程或 :子进程任一命中）
//
// 所有路径都可注入，测试用临时目录造 cpuset/proc 结构，不需要真机。
#pragma once

#include <set>
#include <string>
#include <string_view>

namespace powerd {

struct CpusetPaths {
  std::string procs = "/dev/cpuset/top-app/cgroup.procs";
  std::string tasks = "/dev/cpuset/top-app/tasks";
  std::string proc_root = "/proc";
};

// Each dotted segment starts with an ASCII letter; total length <= 255.
bool valid_package_name(std::string_view p);

// Kin's topapp.txt contains one package name. Only actual file writes renew its TTL.
std::string read_fresh_topapp(const std::string& path, long long wall_ms, long ttl_ms);

// 桌面 / 输入法 / systemui / 无障碍 / phone 不算「前台应用」。
bool foreground_blacklisted(std::string_view p);

struct TopAppScan {
  std::string best;          // 选出的前台包名（"" = 没有可用候选）
  bool want_found = false;   // want 是否出现在 top-app（即使随后被黑名单过滤）
  bool saw_black = false;    // top-app 里只有黑名单进程
  // true = top-app 里有多个不同包且无法确定谁是前台（分屏/小窗/切换过渡）。
  // 此时 best 为空（want 命中时除外），调用方应回落到 last_good / 推送 / dumpsys，
  // 绝不能按 PID 文件顺序猜一个。
  bool ambiguous = false;
};

// 扫 cpuset。候选判定：
//   * 只有一个非黑名单包 → best = 它；
//   * 多个不同包 → 若 want 在候选中（小窗/分屏时游戏仍在 top-app）→ best = want，
//     否则 ambiguous = true、best 为空，交给上层回落；
//   * 只有黑名单包 → best 为空、saw_black = true。
// want 非空时额外报告它是否还在 top-app（小窗/分屏判据）。
TopAppScan scan_top_app(const CpusetPaths& paths,
                        const std::set<std::string>& ignore,
                        const std::string& want = std::string());

// 包名是否还有进程在跑（主进程或 :子进程任一命中）。
bool package_running(std::string_view pkg, const std::string& proc_root = "/proc");

// 进程存活缓存（对齐 Kin PresenceCache）：同一包名在 ttl 内不重复扫 /proc。
class PresenceCache {
 public:
  bool alive(std::string_view pkg, const std::string& proc_root, long now_ms, long ttl_ms);
  void invalidate();

 private:
  std::string pkg_;
  bool val_ = false;
  bool ready_ = false;
  long at_ms_ = 0;
};

// 带缓存的 cpuset 快路径：ttl_ms=300 时同一拍内不重复扫（空结果也缓存，
// 避免 cpuset 读空时每轮扫全表）。
class TopAppCache {
 public:
  bool get(const CpusetPaths& paths, const std::set<std::string>& ignore,
           long now_ms, long ttl_ms, std::string* out, bool* saw_black = nullptr,
           bool* ambiguous = nullptr, const std::string& want = std::string());
  void invalidate();
  bool has_value() const { return ready_; }
  const std::string& value() const { return pkg_; }

 private:
  bool ready_ = false;
  long at_ms_ = 0;
  std::string pkg_;
  bool saw_black_ = false;
  bool ambiguous_ = false;
};

}  // namespace powerd
