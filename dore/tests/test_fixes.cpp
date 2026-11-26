// 2026-11-26 修复回归：配置白名单 / 合成频率表 / FAS cap-floor / GPU 单频表。
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "config.hpp"
#include "gpu_control.hpp"
#include "planner.hpp"
#include "sampler.hpp"
#include "scene_like_controller.hpp"

using namespace powerd;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

void write_file(const std::string& path, const std::string& text) {
  std::ofstream f(path);
  f << text;
}

std::string mkdtemp_dir() {
  char tmpl[] = "/tmp/powerd-fix-test-XXXXXX";
  char* d = ::mkdtemp(tmpl);
  return d ? std::string(d) : std::string();
}

CpuPolicy mk_policy(const std::string& name, std::vector<long> freqs) {
  CpuPolicy p;
  p.name = name;
  p.cpus = {0};
  p.freqs = std::move(freqs);
  p.hardware_max = p.freqs.front();
  p.hardware_min = p.freqs.back();
  p.valid = true;
  return p;
}

}  // namespace

int main() {
  // 1) TAKEOVER_LOAD_MIN 必须在白名单里（修复前 load_file 会丢弃）。
  {
    const std::string dir = mkdtemp_dir();
    check(!dir.empty(), "mkdtemp");
    const std::string conf = dir + "/powerd.conf";
    write_file(conf, "TAKEOVER_LOAD_MIN=0\n");
    ConfigLoader c;
    c.load_defaults();
    std::string err;
    c.load_file(conf, &err);
    check(c.has("TAKEOVER_LOAD_MIN"), "TAKEOVER_LOAD_MIN 应被配置加载器接受");
    check(!c.get_bool("TAKEOVER_LOAD_MIN", true), "TAKEOVER_LOAD_MIN=0 应生效");
  }

  // 2) scaling_available_frequencies 不可读：必须合成阶梯，不能塌到 min。
  {
    const std::string root = mkdtemp_dir();
    check(!root.empty(), "mkdtemp sysfs");
    const std::string pol = root + "/policy0";
    ::mkdir(pol.c_str(), 0755);
    write_file(pol + "/cpuinfo_max_freq", "3000000\n");
    write_file(pol + "/cpuinfo_min_freq", "600000\n");
    write_file(pol + "/scaling_max_freq", "3000000\n");
    write_file(pol + "/scaling_min_freq", "600000\n");
    write_file(pol + "/affected_cpus", "0 1\n");
    write_file(pol + "/scaling_governor", "walt\n");
    // 故意不写 scaling_available_frequencies

    CpuPolicy p;
    check(read_cpu_policy(pol, &p), "read_cpu_policy 应成功");
    check(p.synthetic_freqs, "应标记 synthetic_freqs");
    check(p.freqs.size() >= 10, "合成频率表应有多档，实际 " + std::to_string(p.freqs.size()));
    check(p.freqs.front() == 3000000 && p.freqs.back() == 600000, "合成表端点应保留");

    DailyCapParams d;
    d.pct_big = 50;
    d.pct_mid2 = 50;
    d.pct_mid = 50;
    d.pct_little = 50;
    const auto daily = compute_daily_caps({p}, d);
    check(!daily.empty(), "daily caps 非空");
    if (!daily.empty()) {
      check(daily[0].daily_cap > 600000,
            "日用封顶不能塌到硬件最低，实际 " + std::to_string(daily[0].daily_cap));
      check(daily[0].daily_cap <= 1500000,
            "日用封顶应接近 50%，实际 " + std::to_string(daily[0].daily_cap));
    }
  }

  // 3) FAS_FLOOR > CPU_PCT：floor 不能覆盖 cap。
  {
    std::vector<long> freqs;
    for (long v = 3000000; v >= 600000; v -= 200000) freqs.push_back(v);
    SceneLikeParams sp;
    sp.source = ControlSource::kFas;
    sp.enabled = true;
    sp.target_fps = 60.0;
    sp.floor_pct = 40;             // 40% = 1.2GHz
    sp.cluster_spread_mhz = 0;
    sp.util_gate = false;
    SceneLikeController c;
    c.configure(sp);
    c.set_policy_tops({{"policy0", 600000}});   // 20% = 600MHz
    c.init_policies({mk_policy("policy0", freqs)});
    check(c.states()[0].floor_index >= c.states()[0].cap_index,
          "floor_index 必须 >= cap_index");
    CpuUtilSampler s;
    for (int i = 0; i < 20; ++i) c.tick(s, 1000 + i * 1000, 120.0, 30.0);
    check(c.targets()[0].target_max <= 600000,
          "FAS 目标不得越过 cap，实际 " + std::to_string(c.targets()[0].target_max));
  }

  // 4) GPU 频率表只有 max：百分比不能变成 100%。
  {
    GpuDevice g;
    g.valid = true;
    g.hardware_max = 1200000000;
    g.freqs = {1200000000};
    const long cap = gpu_cap_for_pct(g, 38);
    check(cap > 0 && cap < 500000000,
          "单频表 38% 不应返回 1.2GHz，实际 " + std::to_string(cap));
  }

  if (g_fail == 0) std::printf("fix_regressions: OK\n");
  else std::printf("fix_regressions: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
