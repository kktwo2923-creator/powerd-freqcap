// PerfCpuSampler 测试：注入 fake perf_event_open / read，验证：
//   1. 硬件 PMU 打开失败 -> 回退 /proc/stat
//   2. 打开成功 -> 读取 enabled/running/计数并计算 policy 活跃比例
//   3. read 失败 -> 回退 /proc/stat
//   4. 首次采样仅建立基线，第二次起才有负载
// 测试不依赖真实 perf 权限，也不依赖 perf 命令。
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "sampler.hpp"

using namespace powerd;

namespace {

int g_fail = 0;
void check(bool cond, const std::string& what) {
  if (!cond) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

const char* kStat = "/tmp/powerd-perf-stat";

void write_stat(unsigned long long busy, unsigned long long idle) {
  std::ofstream f(kStat);
  f << "cpu0 " << busy << " 0 0 " << idle << " 0 0 0 0\n";
  f << "cpu1 " << busy << " 0 0 " << idle << " 0 0 0 0\n";
}

// ---- fake perf_event_open ----
struct FakePerf {
  bool allow_open = true;
  int next_fd = 100;
  // fd -> (type, config, cpu)
  std::map<int, std::tuple<int, unsigned long, int>> fds;
  // 每个 fd 的当前读数
  std::map<int, std::array<unsigned long long, 3>> values;  // value, enabled, running
  std::map<int, bool> fail_read;
  int open_calls = 0;
  int cycles_opens = 0;
  int clock_opens = 0;
};

bool g_read_fail = false;
FakePerf g_fake;

int fake_open(int type, int cpu, unsigned long config, int group_fd) {
  (void)group_fd;
  g_fake.open_calls++;
  if (!g_fake.allow_open) return -1;
  int fd = g_fake.next_fd++;
  g_fake.fds[fd] = std::make_tuple(type, config, cpu);
  g_fake.values[fd] = {0, 0, 0};
  if (type == 0) g_fake.cycles_opens++;
  else g_fake.clock_opens++;
  return fd;
}

ssize_t fake_read(int fd, void* buf, size_t len) {
  if (g_read_fail) return -1;
  auto it = g_fake.values.find(fd);
  if (it == g_fake.values.end()) return -1;
  if (len < sizeof(unsigned long long) * 3) return -1;
  unsigned long long* out = static_cast<unsigned long long*>(buf);
  out[0] = it->second[0];
  out[1] = it->second[1];
  out[2] = it->second[2];
  return static_cast<ssize_t>(sizeof(unsigned long long) * 3);
}

CpuPolicy make_policy(const std::string& name, std::vector<int> cpus) {
  CpuPolicy p;
  p.name = name;
  p.cpus = std::move(cpus);
  p.freqs = {1000000, 900000, 800000};
  p.hardware_max = 1000000;
  p.valid = true;
  return p;
}

}  // namespace

int main() {
  // ================================================================
  // 1. perf_event_open 全部失败 -> 回退到 /proc/stat
  // ================================================================
  {
    g_fake = FakePerf();
    g_fake.allow_open = false;
    PerfCpuSampler sampler(fake_open, fake_read);
    bool ok = sampler.initialize({make_policy("policy0", {0})});
    check(!ok, "所有事件打开失败时 initialize 应返回 false");
    check(!sampler.using_perf(), "打开失败后不应处于 perf 模式");

    // 回退路径：仍能基于 /proc/stat 计算负载
    write_stat(100, 900);
    check(sampler.sample(kStat), "回退后采样应成功");
    write_stat(1100, 1900);
    check(sampler.sample(kStat), "回退后第二次采样应成功");
    CpuPolicy p = make_policy("policy0", {0});
    int load = sampler.policy_load(p);
    check(load == 50, "回退到 /proc/stat 后负载应为 50%，实际 " + std::to_string(load));
  }

  // ================================================================
  // 2. 打开成功 -> perf 后端生效
  // ================================================================
  {
    g_fake = FakePerf();
    g_read_fail = false;
    PerfCpuSampler sampler(fake_open, fake_read);
    bool ok = sampler.initialize({make_policy("policy0", {0, 1})});
    check(ok, "事件打开成功时 initialize 应返回 true");
    check(sampler.using_perf(), "应处于 perf 模式");
    // 每个 CPU 两个事件：cycles + task-clock
    check(g_fake.cycles_opens == 2, "应为每个 CPU 打开一次 cycles 事件，实际 " +
                                       std::to_string(g_fake.cycles_opens));
    check(g_fake.clock_opens == 2, "应为每个 CPU 打开一次 task-clock 事件，实际 " +
                                       std::to_string(g_fake.clock_opens));
    check(g_fake.fds.size() == 4, "总共应打开 4 个事件 fd");

    // 首次采样建立基线，此时不应有负载
    for (auto& kv : g_fake.values) kv.second = {1000000, 1000000, 1000000};
    write_stat(100, 900);
    check(sampler.sample(kStat), "perf 采样应成功");
    int load = sampler.policy_load(make_policy("policy0", {0, 1}));
    check(load == -1, "首次采样只建立基线，负载应为 -1，实际 " + std::to_string(load));

    // 第二次采样：task-clock 增量 = 200ms（2 个 CPU 各 100ms），墙钟增量 = 100ms
    // -> 活跃比例 = 200/100 = 200% -> 截断到 100
    for (auto& kv : g_fake.values) {
      kv.second[0] += 100000000ULL;  // +100ms task-clock
      kv.second[1] += 100000000ULL;  // +100ms time_enabled
      kv.second[2] += 100000000ULL;  // +100ms time_running
    }
    check(sampler.sample(kStat), "第二次 perf 采样应成功");
    load = sampler.policy_load(make_policy("policy0", {0, 1}));
    check(load == 100, "双 CPU 各 100% 时 policy 活跃比例应为 100%，实际 " +
                           std::to_string(load));

    // 半忙：task-clock 增量 = 50ms/ CPU，墙钟 = 100ms/ CPU -> 50%
    for (auto& kv : g_fake.values) {
      kv.second[0] += 50000000ULL;
      kv.second[1] += 100000000ULL;
      kv.second[2] += 100000000ULL;
    }
    check(sampler.sample(kStat), "第三次 perf 采样应成功");
    load = sampler.policy_load(make_policy("policy0", {0, 1}));
    check(load == 50, "半忙时活跃比例应为 50%，实际 " + std::to_string(load));
  }

  // ================================================================
  // 3. 多路复用缩放：time_running < time_enabled
  // ================================================================
  {
    g_fake = FakePerf();
    g_read_fail = false;
    PerfCpuSampler sampler(fake_open, fake_read);
    sampler.initialize({make_policy("policy0", {0})});
    for (auto& kv : g_fake.values) kv.second = {0, 1000000, 1000000};
    sampler.sample(kStat);
    // value 增量 20ms，enabled 增量 100ms，running 增量 50ms
    // scale = enabled/running = 2 -> busy = 40ms -> 40/100 = 40%
    for (auto& kv : g_fake.values) {
      kv.second[0] += 20000000ULL;
      kv.second[1] += 100000000ULL;
      kv.second[2] += 50000000ULL;
    }
    sampler.sample(kStat);
    int load = sampler.policy_load(make_policy("policy0", {0}));
    check(load == 40, "多路复用缩放后活跃比例应为 40%，实际 " + std::to_string(load));
  }

  // ================================================================
  // 4. read 失败 -> 关闭 perf 并回退 /proc/stat
  // ================================================================
  {
    g_fake = FakePerf();
    g_read_fail = false;
    PerfCpuSampler sampler(fake_open, fake_read);
    sampler.initialize({make_policy("policy0", {0})});
    write_stat(100, 900);
    sampler.sample(kStat);
    write_stat(1100, 1900);
    sampler.sample(kStat);
    check(sampler.using_perf(), "读失败前应处于 perf 模式");

    g_read_fail = true;
    bool ok = sampler.sample(kStat);
    check(!sampler.using_perf(), "读取失败后应回退到 /proc/stat");
    check(ok, "读取失败时采样仍应返回成功（走 /proc/stat 路径）");

    // 回退后负载应来自 /proc/stat
    g_read_fail = false;
    write_stat(2100, 2900);
    sampler.sample(kStat);
    write_stat(3100, 3900);
    sampler.sample(kStat);
    int load = sampler.policy_load(make_policy("policy0", {0}));
    check(load == 50, "回退后负载应来自 /proc/stat，实际 " + std::to_string(load));
  }

  // ================================================================
  // 5. 部分事件打开失败（cycles 失败）-> 该 CPU 被跳过
  // ================================================================
  {
    g_fake = FakePerf();
    g_read_fail = false;
    PerfCpuSampler sampler(fake_open, fake_read);
    // 用一个只允许 software 类型的 open 包装
    PerfCpuSampler::OpenFn op = [](int type, int cpu, unsigned long config, int group_fd) -> int {
      if (type == 0) return -1;  // cycles 打开失败
      return fake_open(type, cpu, config, group_fd);
    };
    PerfCpuSampler s2(op, fake_read);
    bool ok = s2.initialize({make_policy("policy0", {0})});
    check(!ok, "cycles 打开失败时 initialize 应返回 false");
    check(!s2.using_perf(), "cycles 打开失败后不应处于 perf 模式");
    (void)ok;
  }

  // ================================================================
  // 6. 未在 perf 中注册的 policy -> 回退到 /proc/stat 的 policy_load
  // ================================================================
  {
    g_fake = FakePerf();
    g_read_fail = false;
    PerfCpuSampler sampler(fake_open, fake_read);
    sampler.initialize({make_policy("policy0", {0})});
    write_stat(100, 900);
    sampler.sample(kStat);
    write_stat(1100, 1900);
    sampler.sample(kStat);
    // policy9 未注册，但 /proc/stat 有 cpu0 数据
    CpuPolicy unknown = make_policy("policy9", {0});
    int load = sampler.policy_load(unknown);
    check(load == 50, "未注册 policy 应回退到 /proc/stat 计算，实际 " + std::to_string(load));
  }

  // ================================================================
  // 7. disable_perf 后强制使用 /proc/stat
  // ================================================================
  {
    g_fake = FakePerf();
    g_read_fail = false;
    PerfCpuSampler sampler(fake_open, fake_read);
    sampler.initialize({make_policy("policy0", {0})});
    sampler.disable_perf();
    check(!sampler.using_perf(), "disable_perf 后不应处于 perf 模式");
    write_stat(100, 900);
    sampler.sample(kStat);
    write_stat(1100, 1900);
    sampler.sample(kStat);
    int load = sampler.policy_load(make_policy("policy0", {0}));
    check(load == 50, "disable_perf 后负载来自 /proc/stat，实际 " + std::to_string(load));
  }

  if (g_fail == 0) std::printf("perf_sampler_tests: OK\n");
  return g_fail == 0 ? 0 : 1;
}
