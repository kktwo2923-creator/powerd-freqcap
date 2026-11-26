// CPU 利用率采样：perf_event_open（AUX 后端）+ /proc/stat（fallback）
#include "sampler.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__)
#include <asm/unistd.h>
#include <linux/perf_event.h>
#endif

#include "logger.hpp"

namespace powerd {

namespace {

long now_ms_steady() {
  using namespace std::chrono;
  return static_cast<long>(
      duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// 与 linux/perf_event.h 对齐的最小属性结构（避免非 Android 平台缺少内核头文件）
struct PerfEventAttr {
  uint32_t type;
  uint32_t size;
  uint64_t config;
  union {
    uint64_t sample_period;
    uint64_t sample_freq;
  };
  uint64_t sample_type;
  uint64_t read_format;
  uint64_t flags;
  union {
    uint32_t wakeup_events;
    uint32_t wakeup_watermark;
  };
  uint32_t bp_type;
  union {
    uint64_t bp_addr;
    uint64_t kprobe_func;
    uint64_t uprobe_path;
    uint64_t config1;
  };
  union {
    uint64_t bp_len;
    uint64_t kprobe_addr;
    uint64_t probe_offset;
    uint64_t config2;
  };
  uint64_t branch_sample_type;
  uint64_t sample_regs_user;
  uint32_t sample_stack_user;
  int32_t clockid;
  uint64_t sample_regs_intr;
  uint32_t aux_watermark;
  uint16_t sample_max_stack;
  uint16_t reserved_2;
  uint32_t aux_sample_size;
  uint32_t reserved_3;
  uint64_t sig_data;
  uint64_t config3;
};

#ifndef PERF_TYPE_HARDWARE
#define PERF_TYPE_HARDWARE 0
#endif
#ifndef PERF_TYPE_SOFTWARE
#define PERF_TYPE_SOFTWARE 1
#endif
#ifndef PERF_COUNT_HW_CPU_CYCLES
#define PERF_COUNT_HW_CPU_CYCLES 0
#endif
#ifndef PERF_COUNT_HW_CPU_CLOCK
#define PERF_COUNT_HW_CPU_CLOCK 2
#endif
#ifndef PERF_COUNT_SW_TASK_CLOCK
#define PERF_COUNT_SW_TASK_CLOCK 1
#endif
#ifndef PERF_FORMAT_TOTAL_TIME_ENABLED
#define PERF_FORMAT_TOTAL_TIME_ENABLED (1ULL << 0)
#endif
#ifndef PERF_FORMAT_TOTAL_TIME_RUNNING
#define PERF_FORMAT_TOTAL_TIME_RUNNING (1ULL << 1)
#endif
#ifndef PERF_FLAG_FD_CLOEXEC
#define PERF_FLAG_FD_CLOEXEC (1ULL << 3)
#endif

#if !defined(__NR_perf_event_open)
#if defined(__arm__) || defined(__aarch64__)
#define __NR_perf_event_open 241
#elif defined(__x86_64__)
#define __NR_perf_event_open 298
#else
#define __NR_perf_event_open (-1)
#endif
#endif

int sys_perf_event_open(PerfEventAttr* attr, pid_t pid, int cpu, int group_fd, unsigned long flags) {
#if defined(__linux__) && (__NR_perf_event_open > 0)
  return static_cast<int>(syscall(__NR_perf_event_open, attr, pid, cpu, group_fd, flags));
#else
  (void)attr;
  (void)pid;
  (void)cpu;
  (void)group_fd;
  (void)flags;
  errno = ENOSYS;
  return -1;
#endif
}

// 静态校验：手写结构必须与内核 perf_event_attr 布局一致（仅在有内核头时启用）
static_assert(sizeof(PerfEventAttr) == 136, "perf_event_attr 布局不匹配");

struct PerfReadData {
  uint64_t value;
  uint64_t time_enabled;
  uint64_t time_running;
};

}  // namespace

bool parse_proc_stat(const std::string& text, ProcStatSnapshot* out) {
  if (!out) return false;
  out->cpus.clear();
  out->valid = false;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream ls(line);
    std::string tag;
    if (!(ls >> tag)) continue;
    if (tag != "cpu" && (tag.size() < 4 || tag.compare(0, 3, "cpu") != 0)) continue;
    if (tag != "cpu" && tag.find_first_not_of("0123456789", 3) != std::string::npos) continue;
    uint64_t user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
    if (!(ls >> user >> nice >> sys >> idle)) continue;
    ls >> iowait >> irq >> softirq >> steal;
    CpuTime t;
    t.idle = idle + iowait;
    t.busy = user + nice + sys + irq + softirq + steal;
    t.total = t.busy + t.idle;
    out->cpus[tag] = t;
  }
  out->valid = !out->cpus.empty();
  return out->valid;
}

bool CpuUtilSampler::sample(const std::string& path) {
  std::ifstream in(path);
  if (!in) {
    Logger::instance().log_throttled(LogLevel::kWarn, "sampler_read:" + path, 60000,
                                    "读取 " + path + " 失败");
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  ProcStatSnapshot snap;
  if (!parse_proc_stat(ss.str(), &snap)) {
    Logger::instance().log_throttled(LogLevel::kWarn, "sampler_parse:" + path, 60000,
                                    path + " 解析失败");
    return false;
  }
  if (has_baseline_) {
    prev_ = last_;
    primed_ = true;
  }
  last_ = std::move(snap);
  has_baseline_ = true;
  return true;
}

int CpuUtilSampler::policy_load(const CpuPolicy& policy) const {
  if (!primed_) return -1;
  std::vector<int> cpus = policy.cpus;
  if (cpus.empty() && policy.name.rfind("policy", 0) == 0) {
    try {
      cpus.push_back(std::stoi(policy.name.substr(6)));
    } catch (...) {
      return -1;
    }
  }
  if (cpus.empty()) return -1;
  uint64_t busy = 0, total = 0;
  for (int cpu : cpus) {
    auto a = prev_.cpus.find("cpu" + std::to_string(cpu));
    auto b = last_.cpus.find("cpu" + std::to_string(cpu));
    if (a == prev_.cpus.end() || b == last_.cpus.end()) continue;
    uint64_t db = b->second.busy >= a->second.busy ? b->second.busy - a->second.busy : 0;
    uint64_t dt = b->second.total >= a->second.total ? b->second.total - a->second.total : 0;
    busy += db;
    total += dt;
  }
  return total ? std::min(100, static_cast<int>(busy * 100 / total)) : -1;
}

int CpuUtilSampler::total_load() const {
  if (!primed_) return -1;
  auto a = prev_.cpus.find("cpu");
  auto b = last_.cpus.find("cpu");
  if (a == prev_.cpus.end() || b == prev_.cpus.end()) return -1;
  const uint64_t db = b->second.busy >= a->second.busy ? b->second.busy - a->second.busy : 0;
  const uint64_t dt = b->second.total >= a->second.total ? b->second.total - a->second.total : 0;
  if (dt == 0) return -1;
  return std::min(100, static_cast<int>(db * 100 / dt));
}

// ---------------------------------------------------------------- PerfCpuSampler

PerfCpuSampler::PerfCpuSampler(OpenFn op, ReadFn rd)
    : open_(std::move(op)), read_(std::move(rd)) {}

PerfCpuSampler::~PerfCpuSampler() { close_all(); }

void PerfCpuSampler::close_all() {
  for (auto& kv : counters_) {
    for (auto& c : kv.second.cycles)
      if (c.fd >= 0) ::close(c.fd);
    for (auto& c : kv.second.clock)
      if (c.fd >= 0) ::close(c.fd);
  }
  counters_.clear();
}

void PerfCpuSampler::disable_perf() {
  close_all();
  perf_ready_ = false;
  perf_primed_ = false;
}

bool PerfCpuSampler::initialize(const std::vector<CpuPolicy>& policies) {
  policies_ = policies;
  close_all();
  perf_ready_ = false;
  perf_primed_ = false;
  if (policies.empty()) return false;

  // 通过 syscall 直接打开，不依赖 perf 命令；OpenFn 可注入以便测试。
  auto open_one = [&](uint32_t type, uint64_t config, int cpu) -> int {
    if (open_) {
      // 注入路径：type / config / cpu 由 fake 自行解释
      return open_(static_cast<int>(type), cpu, config, 0);
    }
    PerfEventAttr attr;
    std::memset(&attr, 0, sizeof(attr));
    attr.type = type;
    attr.size = sizeof(attr);
    attr.config = config;
    // perf_attr flags: disabled=bit0, inherit=bit1, exclude_kernel=bit5, exclude_hv=bit6
    attr.flags = (1ULL << 5) | (1ULL << 6);
    attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
    return sys_perf_event_open(&attr, 0, cpu, -1, PERF_FLAG_FD_CLOEXEC);
  };

  for (const auto& p : policies) {
    std::vector<int> cpus = p.cpus;
    if (cpus.empty() && p.name.rfind("policy", 0) == 0) {
      try {
        cpus.push_back(std::stoi(p.name.substr(6)));
      } catch (...) {
      }
    }
    if (cpus.empty()) continue;

    PolicyCounters pc;
    for (int cpu : cpus) {
      Counter cyc;
      cyc.fd = open_one(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES, cpu);
      if (cyc.fd < 0) continue;
      Counter clk;
      clk.fd = open_one(PERF_TYPE_SOFTWARE, PERF_COUNT_SW_TASK_CLOCK, cpu);
      if (clk.fd < 0) {
        ::close(cyc.fd);
        continue;
      }
      pc.cycles.push_back(cyc);
      pc.clock.push_back(clk);
    }
    if (!pc.cycles.empty()) counters_[p.name] = std::move(pc);
  }

  if (counters_.empty()) {
    Logger::instance().warn("perf_event_open 不可用（权限/内核不支持），回退到 /proc/stat");
    return false;
  }
  perf_ready_ = true;
  Logger::instance().info("perf_event_open 就绪，覆盖 " + std::to_string(counters_.size()) + " 个 policy");
  return true;
}

bool PerfCpuSampler::read_counters() {
  bool ok = true;
  for (auto& kv : counters_) {
    for (auto* vec : {&kv.second.cycles, &kv.second.clock}) {
      for (auto& c : *vec) {
        PerfReadData d{};
        ssize_t n;
        if (read_) {
          n = read_(c.fd, &d, sizeof(d));
        } else {
          n = ::read(c.fd, &d, sizeof(d));
        }
        if (n != static_cast<ssize_t>(sizeof(d))) {
          ok = false;
          continue;
        }
        // 计算与上一次读数的增量（首次读数时增量为 0）
        if (c.has_prev) {
          c.delta_value = d.value >= c.prev_value ? d.value - c.prev_value : 0;
          c.delta_enabled =
              d.time_enabled >= c.prev_enabled ? d.time_enabled - c.prev_enabled : 0;
          c.delta_running =
              d.time_running >= c.prev_running ? d.time_running - c.prev_running : 0;
        } else {
          c.delta_value = 0;
          c.delta_enabled = 0;
          c.delta_running = 0;
        }
        c.value = d.value;
        c.time_enabled = d.time_enabled;
        c.time_running = d.time_running;
        c.prev_value = d.value;
        c.prev_enabled = d.time_enabled;
        c.prev_running = d.time_running;
        c.has_prev = true;
      }
    }
  }
  return ok;
}

bool PerfCpuSampler::sample(const std::string& proc_stat_path) {
  if (!perf_ready_) return CpuUtilSampler::sample(proc_stat_path);
  if (!read_counters()) { Logger::instance().warn("perf 读取失败，回退到 /proc/stat"); disable_perf(); return CpuUtilSampler::sample(proc_stat_path); }
  perf_primed_=true;
  CpuUtilSampler::sample(proc_stat_path);
  return true;
}
int PerfCpuSampler::policy_load(const CpuPolicy& policy) const {
  if (!perf_ready_ || !perf_primed_) return CpuUtilSampler::policy_load(policy);
  auto it=counters_.find(policy.name); if(it==counters_.end()) return CpuUtilSampler::policy_load(policy);
  uint64_t busy=0,wall=0; int samples=0;
  for(size_t i=0;i<it->second.cycles.size()&&i<it->second.clock.size();++i){
    const Counter& clk=it->second.clock[i]; const Counter& cyc=it->second.cycles[i];
    if(!clk.has_prev||!cyc.has_prev) continue;
    uint64_t de=clk.delta_enabled; uint64_t dr=clk.delta_running; uint64_t dv=clk.delta_value;
    (void)cyc; if(!de||!dr) continue; double scale=static_cast<double>(de)/dr;
    busy+=static_cast<uint64_t>(dv*scale); wall+=de; ++samples;
  }
  if(!samples||!wall) return -1;
  return std::min(100,static_cast<int>(std::max(0.0,std::min(1.0,static_cast<double>(busy)/wall))*100.0));
}
long read_long_file(const std::string& p, long d) {
  std::ifstream f(p);
  long v = d;
  return f && (f >> v) ? v : d;
}

std::string read_text_file(const std::string& p, const std::string& d) {
  std::ifstream f(p);
  std::string s;
  return f && std::getline(f, s) ? s : d;
}

bool parse_schedstat(const std::string& text, std::map<int, uint64_t>* out) {
  if (!out) return false;
  out->clear();
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("cpu", 0) != 0) continue;   // 跳过 version/domain 行
    std::istringstream ls(line);
    std::string tag;
    if (!(ls >> tag)) continue;
    int cpu = -1;
    try {
      cpu = std::stoi(tag.substr(3));
    } catch (...) {
      continue;
    }
    // 字段：tag yld_count sched_count sched_goidle ttwu_count ttwu_local rq_cpu_time ...
    uint64_t f1 = 0, f2 = 0, f3 = 0, f4 = 0, f5 = 0, rq_ns = 0;
    if (!(ls >> f1 >> f2 >> f3 >> f4 >> f5 >> rq_ns)) continue;
    (*out)[cpu] = rq_ns;
  }
  return !out->empty();
}

bool SchedStatCpuSampler::sample(const std::string& path) {
  std::ifstream in(path);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  std::map<int, uint64_t> now_busy;
  if (!parse_schedstat(ss.str(), &now_busy)) return false;
  const long wall = now_ms_steady();
  if (!primed_) {
    primed_ = true;
    prev_busy_ = now_busy;
    last_busy_ = now_busy;
    prev_wall_ms_ = wall;
    last_wall_ms_ = wall;
    return true;
  }
  prev_busy_.swap(last_busy_);
  last_busy_ = now_busy;
  prev_wall_ms_ = last_wall_ms_;
  last_wall_ms_ = wall;
  return true;
}

int SchedStatCpuSampler::policy_load(const CpuPolicy& policy) const {
  if (!primed_) return -1;
  const long dt_ms = last_wall_ms_ - prev_wall_ms_;
  if (dt_ms <= 0) return -1;
  std::vector<int> cpus = policy.cpus;
  if (cpus.empty() && policy.name.rfind("policy", 0) == 0) {
    try {
      cpus.push_back(std::stoi(policy.name.substr(6)));
    } catch (...) {
      return -1;
    }
  }
  if (cpus.empty()) return -1;
  uint64_t busy_ns = 0;
  int hit = 0;
  for (int cpu : cpus) {
    auto a = prev_busy_.find(cpu);
    auto b = last_busy_.find(cpu);
    if (a == prev_busy_.end() || b == last_busy_.end()) continue;
    if (b->second >= a->second) busy_ns += b->second - a->second;
    ++hit;
  }
  if (hit == 0) return -1;
  const double total_ns = static_cast<double>(dt_ms) * 1000000.0 * hit;
  if (total_ns <= 0.0) return -1;
  const double pct = static_cast<double>(busy_ns) * 100.0 / total_ns;
  return static_cast<int>(std::min(100.0, std::max(0.0, pct)));
}

std::vector<long> read_long_list(const std::string& p) {
  std::ifstream f(p);
  std::vector<long> o;
  std::string line, t;
  if (!f || !std::getline(f, line)) return o;
  std::istringstream ss(line);
  while (ss >> t) {
    for (char& c : t)
      if (c == ',') c = ' ';
    std::istringstream ts(t);
    long v;
    while (ts >> v) o.push_back(v);
  }
  return o;
}

bool read_cpu_policy(const std::string& base, CpuPolicy* out) {
  if (!out) return false;
  CpuPolicy p;
  p.name = base.substr(base.find_last_of('/') + 1);
  p.base_path = base;
  p.freqs = read_long_list(base + "/scaling_available_frequencies");
  if (p.freqs.empty()) {
    // 表不可读（SELinux/内核裁剪/容器）：不要只塞 [max,min] 两个端点。
    // 所有控制器都会“向下吸附到第一个 <= 目标的频点”，两点表会直接吸到 min，
    // 把 44%/60% 的配置写成硬件最低频。这里按 max/min 生成近似阶梯，
    // 写回节点时由内核按真实频点 clamp（cpufreq 的 RELATION_L 语义）。
    p.synthetic_freqs = true;
    const long mx = read_long_file(base + "/cpuinfo_max_freq");
    const long mn = read_long_file(base + "/cpuinfo_min_freq");
    if (mx > 0 && mn > 0 && mn < mx) {
      const int steps = 16;
      for (int i = 0; i <= steps; ++i) {
        p.freqs.push_back(mn + (mx - mn) * i / steps);
      }
    } else if (mx > 0) {
      const long low = std::max<long>(1, mx / 8);
      const int steps = 8;
      for (int i = 0; i <= steps; ++i) {
        p.freqs.push_back(low + (mx - low) * i / steps);
      }
      if (mn > 0 && mn < low) p.freqs.push_back(mn);
    } else if (mn > 0) {
      p.freqs.push_back(mn);
    }
  }
  std::sort(p.freqs.begin(), p.freqs.end(), std::greater<long>());
  p.freqs.erase(std::unique(p.freqs.begin(), p.freqs.end()), p.freqs.end());
  for (long v : read_long_list(base + "/affected_cpus")) p.cpus.push_back(static_cast<int>(v));
  if (p.cpus.empty() && p.name.rfind("policy", 0) == 0) {
    try {
      p.cpus.push_back(std::stoi(p.name.substr(6)));
    } catch (...) {
    }
  }
  p.hardware_max = read_long_file(base + "/cpuinfo_max_freq");
  p.hardware_min = read_long_file(base + "/cpuinfo_min_freq");
  p.current_max = read_long_file(base + "/scaling_max_freq");
  p.current_min = read_long_file(base + "/scaling_min_freq");
  p.governor = read_text_file(base + "/scaling_governor");
  p.valid = !p.freqs.empty() && !p.cpus.empty();
  *out = p;
  return p.valid;
}

std::vector<CpuPolicy> discover_cpu_policies(const std::string& root) {
  std::vector<CpuPolicy> o;
  for (int i = 0; i < 256; ++i) {
    std::string b = root + "/policy" + std::to_string(i);
    struct stat st;
    if (stat(b.c_str(), &st)) continue;
    CpuPolicy p;
    if (read_cpu_policy(b, &p)) o.push_back(p);
  }
  return o;
}

}  // namespace powerd
