// CPU 利用率采样：/proc/stat 快照 + perf_event_open（AUX 后端）
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <sys/types.h>

namespace powerd {

// 单个 CPU 核的 jiffies 累计值
struct CpuTime {
  uint64_t busy = 0;
  uint64_t idle = 0;
  uint64_t total = 0;
};

// /proc/stat 一次采样的结果
struct ProcStatSnapshot {
  // key = "cpu0", "cpu1" ... 也含 "cpu" 汇总
  std::map<std::string, CpuTime> cpus;
  bool valid = false;
};

// CPU policy 描述：policy 目录 + 频率表 + 归属 CPU
struct CpuPolicy {
  std::string name;              // 例如 "policy0"
  std::string base_path;         // /sys/devices/system/cpu/cpufreq/policy0
  std::vector<long> freqs;       // scaling_available_frequencies（降序，符合 sysfs 惯例）
  std::vector<int> cpus;         // affected_cpus
  long hardware_max = 0;         // cpuinfo_max_freq
  long hardware_min = 0;
  long current_max = 0;          // 当前 scaling_max_freq
  long current_min = 0;
  std::string governor;
  // true = scaling_available_frequencies 不可读，freqs 由 cpuinfo_max/min 合成。
  // 合成表用于吸附时的近似档位；写回节点时内核会按真实频点 clamp。
  bool synthetic_freqs = false;
  bool valid = false;
};

// 解析 /proc/stat 内容
bool parse_proc_stat(const std::string& text, ProcStatSnapshot* out);

// 采样器：保留前后两次快照以计算差值负载
class CpuUtilSampler {
 public:
  virtual ~CpuUtilSampler() = default;

  // 读取 /proc/stat（path 可注入以便测试）
  virtual bool sample(const std::string& proc_stat_path = "/proc/stat");

  // 计算某 policy 的负载百分比（0-100）
  // 依据 policy 的 affected_cpus 聚合；缺少数据时返回 -1
  virtual int policy_load(const CpuPolicy& policy) const;

  // 全机负载百分比（0-100）：/proc/stat 的 "cpu" 汇总行，缺基线返回 -1。
  // 给温控预测的负载偏置用，不需要按 policy 拆分。
  int total_load() const;

  const ProcStatSnapshot& last() const { return last_; }
  bool has_baseline() const { return has_baseline_; }
  // 首次采样仅建立基线，第二次起才有负载
  bool primed() const { return primed_; }

 protected:
  ProcStatSnapshot prev_;
  ProcStatSnapshot last_;
  bool has_baseline_ = false;
  bool primed_ = false;
};

// /proc/schedstat 采样后端（SCENE_STAT_METHOD=2）。
//
// 每行 cpuN 的第 7 个字段是 rq_cpu_time（该 runqueue 上任务的累计运行时间，单位 ns），
// 用它算"这段时间里这个 cpu 有多忙"：Δrq_cpu_time / (Δ墙上时间 × 核数)。
// 与 /proc/stat 的区别是它统计的是**任务真实在跑**的时间，不含 idle/steal 的干扰，
// 更接近 Scene limiter.conf 里 stat_method=2 的口径。
class SchedStatCpuSampler final : public CpuUtilSampler {
 public:
  // 读取并解析一份 /proc/schedstat；成功返回 true
  bool sample(const std::string& path = "/proc/schedstat") override;
  // policy 负载百分比（0-100），没有两次采样时返回 -1
  int policy_load(const CpuPolicy& policy) const override;
  bool primed() const { return primed_; }
  const std::map<int, uint64_t>& last_busy() const { return last_busy_; }
  // 供测试：直接指定两次采样的墙上时间（ms）
  void debug_set_wall(long prev_ms, long last_ms) {
    prev_wall_ms_ = prev_ms;
    last_wall_ms_ = last_ms;
  }

 private:
  std::map<int, uint64_t> prev_busy_;
  std::map<int, uint64_t> last_busy_;
  long prev_wall_ms_ = 0;
  long last_wall_ms_ = 0;
  bool primed_ = false;
};

// 解析 /proc/schedstat 文本：cpuN -> rq_cpu_time(ns)
bool parse_schedstat(const std::string& text, std::map<int, uint64_t>* out);

// perf_event_open 采样后端（AUX 使用）。
//
// 每个 policy 按 affected_cpus 打开两个事件：
//   - PERF_TYPE_HARDWARE / PERF_COUNT_HW_CPU_CYCLES
//   - PERF_TYPE_SOFTWARE / PERF_COUNT_SW_TASK_CLOCK
// 读取 value / time_enabled / time_running，按 enabled/running 做多路复用缩放，
// 由 task-clock 增量与 time_enabled 增量之比得到该 policy 的活跃比例（0-100）。
//
// 若 perf_event_open 打开失败（无权限 / 内核不支持 / 非 Android 平台），
// 自动回退到 /proc/stat 方案，行为与 CpuUtilSampler 一致。
class PerfCpuSampler final : public CpuUtilSampler {
 public:
  // 打开事件：type(PERF_TYPE_*) / config / cpu / group_fd -> fd，失败返回 -1
  using OpenFn = std::function<int(int, int, unsigned long, int)>;
  // 读取事件：fd / buf / len -> 读取字节数
  using ReadFn = std::function<ssize_t(int, void*, size_t)>;

  explicit PerfCpuSampler(OpenFn open_fn = {}, ReadFn read_fn = {});
  ~PerfCpuSampler() override;

  // 为给定 policy 列表打开 perf 事件；成功返回 true
  bool initialize(const std::vector<CpuPolicy>& policies);

  // 采样：优先 perf，失败时回退 /proc/stat
  bool sample(const std::string& proc_stat_path = "/proc/stat") override;

  // policy 活跃比例（0-100），不可用时返回 -1
  int policy_load(const CpuPolicy& policy) const override;

  // 当前是否真的在使用 perf 后端
  bool using_perf() const { return perf_ready_; }
  // 强制关闭 perf 后端（回到 /proc/stat）
  void disable_perf();

  // 已成功打开事件的 policy 名称
  std::vector<std::string> perf_policies() const;

 private:
  struct Counter {
    int fd = -1;
    uint64_t value = 0;
    uint64_t time_enabled = 0;
    uint64_t time_running = 0;
    // 与上一次读数之间的增量（读数时计算）
    uint64_t delta_value = 0;
    uint64_t delta_enabled = 0;
    uint64_t delta_running = 0;
    // 上一次读数（用于计算增量）
    uint64_t prev_value = 0;
    uint64_t prev_enabled = 0;
    uint64_t prev_running = 0;
    bool has_prev = false;
  };
  struct PolicyCounters {
    std::vector<Counter> cycles;
    std::vector<Counter> clock;
  };

  std::map<std::string, PolicyCounters> counters_;
  std::vector<CpuPolicy> policies_;
  OpenFn open_;
  ReadFn read_;
  bool perf_ready_ = false;
  bool perf_primed_ = false;

  bool read_counters();
  void close_all();
};

// 发现系统中的 CPU policy（扫描 /sys/devices/system/cpu/cpufreq/policy*）
std::vector<CpuPolicy> discover_cpu_policies(
    const std::string& cpufreq_root = "/sys/devices/system/cpu/cpufreq");

// 读取单个 policy 的频率表与状态
bool read_cpu_policy(const std::string& base_path, CpuPolicy* out);

// 从 sysfs 读取一个整数属性（失败返回 def）
long read_long_file(const std::string& path, long def = 0);
// 读取整行文本（失败返回 def）
std::string read_text_file(const std::string& path, const std::string& def = "");
// 读取空格/逗号分隔的整数列表
std::vector<long> read_long_list(const std::string& path);

}  // namespace powerd
