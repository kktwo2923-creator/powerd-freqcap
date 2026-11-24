// 目标进程"最重线程"利用率采样（对齐 fas-rs 4.9.1 cpu_common::process_monitor）。
//
// FAS 的 util 反馈项要的不是整簇占用率，而是**目标进程里最忙那条线程**的 CPU 利用率
// （单核 = 1.0，多核线程可 >1）。fas-rs 的做法：
//   * 每 1 s 重新扫一遍 /proc/<pid>/task，按瞬时利用率排序取前 8 条线程；
//   * 每 300 ms 对这 8 条线程算一次 utime+stime 增量 / 墙上时间，取最大值；
//   * 拿不到 pid / 没有数据时返回 -1（未知），调用方据此跳过 util 门限。
// dore 原先只有整簇的 /proc/stat 负载，没法直接当 util 用（8 核平均会把游戏主线程
// 的 80% 摊成 10%，util 门限会把频率一路压到底），所以单独实现一份线程级采样。
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace powerd {

// 在 /proc/<pid>/cmdline 里按包名找主进程。精确匹配优先，其次 "pkg:xxx" 子进程。
// 找不到返回 -1。proc_root 可注入（测试用假 /proc 树）。
int find_app_pid(const std::string& pkg, const std::string& proc_root = "/proc");

class ThreadUtilSampler {
 public:
  explicit ThreadUtilSampler(std::string proc_root = "/proc")
      : proc_root_(std::move(proc_root)) {}

  void set_proc_root(const std::string& root) { proc_root_ = root; }
  const std::string& proc_root() const { return proc_root_; }

  int pid() const { return pid_; }
  // 切换目标进程：pid 变了就清空跟踪状态（与 fas-rs ProcessMonitor::set_pid 一致）
  void set_pid(int pid);
  void reset() { set_pid(-1); }

  // 采样：返回最重线程利用率（单核 = 1.0），未知返回 -1。
  // 300 ms 内重复调用直接返回上次结果（fas-rs 同款节流）。
  double update(long now_ms);

  // 当前最热线程（利用率最高的那条），未知返回 -1
  int hottest_tid() const { return hottest_tid_; }
  // 最热线程当前所在的 CPU（读 /proc/<pid>/task/<tid>/stat 的 processor 字段），
  // 未知返回 -1。Scene/FAS 用它决定"关键簇"（主线程所在簇 min=max）。
  int hottest_cpu() const;

  // 供测试/日志
  size_t tracked_threads() const { return top_.size(); }
  size_t all_threads() const { return all_.size(); }

 private:
  struct Tracker {
    long last_ticks = 0;
    long last_ms = 0;
    double usage = 0.0;
    bool primed = false;
  };

  bool read_ticks(int tid, long* ticks) const;
  void refresh_thread_list(long now_ms);
  std::string stat_path(int tid) const;

  std::string proc_root_;
  int pid_ = -1;
  std::map<int, Tracker> all_;   // 全量线程（只为刷新 top_ 用）
  std::vector<int> top_;         // 最重的 8 条线程
  long last_update_ms_ = 0;
  long last_list_ms_ = 0;
  double last_util_ = -1.0;
  int hottest_tid_ = -1;
};

}  // namespace powerd
