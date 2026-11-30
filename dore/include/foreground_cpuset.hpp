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

// Kin validPackageName：至少含一个点，只允许 [A-Za-z0-9._]，长度 1..255。
bool valid_package_name(std::string_view p);

// 桌面 / 输入法 / systemui / 无障碍 / phone 不算「前台应用」。
bool foreground_blacklisted(std::string_view p);

struct TopAppScan {
  std::string best;          // 选出的前台包名（"" = 没有可用候选）
  bool want_found = false;   // want 是否出现在 top-app（即使随后被黑名单过滤）
  bool saw_black = false;    // top-app 里只有黑名单进程
};

// 扫 cpuset，best = 最后一个非黑名单包（与 Kin 一致：后面的覆盖前面的）。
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
           long now_ms, long ttl_ms, std::string* out, bool* saw_black = nullptr);
  void invalidate();
  bool has_value() const { return ready_; }
  const std::string& value() const { return pkg_; }

 private:
  bool ready_ = false;
  long at_ms_ = 0;
  std::string pkg_;
  bool saw_black_ = false;
};

}  // namespace powerd
