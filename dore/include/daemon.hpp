// 守护进程生命周期与状态发布
//
// 职责：
//   1. 以单实例方式启动（写 powerd.lock/pid，含 starttime 防 PID 复用）
//   2. 维护 $MODDIR/state 与 $RUN_DIR/status（KEY=VALUE，供 api.sh 读取）
//   3. 提供 --daemon / --stop / --restart / --status / --probe 子命令
//
// 目标：模块里只有 powerd-core 一个进程，状态只有一个来源，
//       不再依赖 shell 包装器猜测 alive/state。
#pragma once

#include <string>
#include <vector>

namespace powerd {

// 状态快照：每轮控制循环更新一次，发布到 run/status
struct DaemonState {
  std::string state = "normal";   // normal / game / stopped
  std::string game_proc = "none";
  std::string game_pkg;
  std::string game_pid;
  std::string last_seen;
  std::string gpu_result = "unknown";
  std::string screen = "on";
  std::string scene = "interactive";
  std::string soc;
  // ── 智能监控用的扩展字段（WebUI/APP 一次性取走，避免多次 fork）──
  std::string fg;                      // 前台包名
  std::string limit_mode = "basic";    // 实际生效的限频模式（含 scene=频率接管）
  std::string aux_mode = "scene";      // 辅助调速器模式：scene / step
  std::string band_pct;                // 自学习甜点上沿百分比（空 = 未学习）
  std::string util;                    // FAS 最重线程 util（0~1，空 = 无）
  std::string fps;                     // FAS 实测帧率（空 = 无）
  std::string cpu_temp;                // CPU 温度（℃）
  std::string batt_temp;               // 电池温度（℃）
  std::string min_lock;                // 当前被 min 锁定的 policy（空 = 无）
  std::string takeover = "0";          // 1 = 频率接管生效中
  std::string strategy = "dynamic";    // dynamic / cap / smart
  std::string smart_state;             // 六态智能模式当前状态
  std::string smart_alpha;             // 智能学习有效 alpha
};

// 守护进程管理：路径、状态文件、生命周期
class DaemonManager {
 public:
  DaemonManager(std::string module_dir, std::string config_path);

  const std::string& module_dir() const { return module_dir_; }
  const std::string& run_dir() const { return run_dir_; }
  const std::string& state_file() const { return state_file_; }
  const std::string& status_file() const { return status_file_; }
  const std::string& pid_file() const { return pid_file_; }

  // 写入 pid + starttime 锁文件，返回是否成功抢到锁
  bool acquire_lock();
  // 释放锁（仅当锁里的 pid 是自己）
  void release_lock();

  // 读取锁文件里的 pid；进程不存在或 starttime 不匹配时返回 -1
  long read_locked_pid() const;
  // 锁文件里的进程是否仍然存活
  bool locked_alive() const;

  // 发布状态到 $MODDIR/state 与 $RUN_DIR/status
  bool publish(const DaemonState& st);

  // 读取当前已发布的状态
  DaemonState read_published() const;

  // 停止由本模块启动的守护进程（含按 cmdline 兜底清理残留实例）
  // 返回被清理的进程数
  int stop_running();

  // 当前进程是否已经是守护实例（检测重复启动）
  bool already_running() const;

  // 进程 starttime（/proc/<pid>/stat 第 22 字段），读不到返回空
  static std::string proc_starttime(long pid);
  // 按 cmdline 精确匹配本模块 powerd-core 的进程 pid 列表
  std::vector<long> find_core_pids() const;

 private:
  std::string module_dir_;
  std::string config_path_;
  std::string run_dir_;
  std::string state_file_;
  std::string status_file_;
  std::string lock_dir_;
  std::string pid_file_;
};

// 读取系统 soc 名称（用于 status 字段）
std::string detect_soc_model();

}  // namespace powerd
