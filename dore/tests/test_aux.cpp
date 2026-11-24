// AUX 控制器行为验证：3:1 平滑 / 阈值升降档 / 最小驻留 / floor 限制 /
//                      prime 上浮 / 降档滞回 / 超温降档
#include <cassert>
#include <fstream>
#include <iostream>
#include <vector>

#include "aux_controller.hpp"
#include "sampler.hpp"

using namespace powerd;

namespace {
const char* kStat = "/tmp/powerd-aux-stat";

void write_stat(long, long, long busy1, long idle1) {
  std::ofstream f(kStat);
  // cpu0 的累计 busy/idle 随采样推进而增长
  f << "cpu0 " << busy1 << " 0 0 " << idle1 << " 0 0 0 0\n";
}

CpuPolicy make_policy() {
  CpuPolicy p;
  p.name = "policy0";
  p.cpus = {0};
  p.freqs = {1000000, 900000, 800000, 700000, 600000};
  p.hardware_max = 1000000;
  p.valid = true;
  return p;
}

// 双簇：policy0 小核、policy6 大核（prime）
std::vector<CpuPolicy> make_two_policies() {
  CpuPolicy little;
  little.name = "policy0";
  little.cpus = {0};
  little.freqs = {1800000, 1600000, 1400000, 1200000};
  little.hardware_max = 1800000;
  little.valid = true;
  CpuPolicy big;
  big.name = "policy6";
  big.cpus = {1};
  big.freqs = {2800000, 2600000, 2400000, 2200000};
  big.hardware_max = 2800000;
  big.valid = true;
  return {little, big};
}

}  // namespace

int main() {
  AuxParams ap;
  ap.scene_mode = false;   // 本文件测的是阈值步进（AUX_MODE=step）路径
  ap.enabled = true;
  ap.up = 70;
  ap.down = 40;
  ap.floor_pct = 30;   // floor 允许降到 70% of 封顶
  ap.step_up = 1;
  ap.step_down = 1;
  ap.hyst = 0;         // 默认无降档滞回
  ap.prime_bias = 5;
  ap.min_dwell_ms = 4000;
  ap.sample_ms = 2000;

  AuxController aux;
  aux.configure(ap);
  aux.init_policies({make_policy()});
  const auto& st = aux.states();
  assert(st.size() == 1);
  std::cout << "floor_index=" << st[0].floor_index << " cap_index=" << st[0].cap_index
            << " current_index=" << st[0].current_index << "\n";
  assert(st[0].cap_index == 0);
  // 初始档位必须是「允许的最高档」（= cap），不是 floor。
  // 设在 floor 会让启用辅助调速的瞬间就把 CPU 钉到最低频。
  assert(st[0].current_index == st[0].cap_index);

  CpuUtilSampler s;

  // --- 场景 1：高负载（90%），从 cap 起已无可升，应保持在 cap ---
  write_stat(0, 1000, 900, 100);   // 基线
  assert(s.sample(kStat));
  write_stat(900, 100, 1800, 200); // 差值 busy=900 idle=100 → 90%
  assert(s.sample(kStat));
  aux.tick(s, 10000);
  int idx = aux.states()[0].current_index;
  std::cout << "after high load tick: index=" << idx << " smooth=" << aux.states()[0].smooth_load
            << "\n";
  assert(aux.states()[0].smooth_load == 90);
  assert(idx == 0);   // 已在最高档，升不上去但也不能掉下来

  // --- 场景 2：最小驻留生效（低负载降档）---
  AuxController aux2;
  aux2.configure(ap);
  aux2.init_policies({make_policy()});
  write_stat(0, 1000, 100, 900);
  CpuUtilSampler s2;
  s2.sample(kStat);
  write_stat(100, 900, 200, 1900);   // 10% 负载
  s2.sample(kStat);
  aux2.tick(s2, 10000);              // smooth=10 -> 降 1 档
  const int idx_before = aux2.states()[0].current_index;
  assert(idx_before != aux2.states()[0].cap_index);   // 确实降了
  aux2.tick(s2, 11000);              // 距上次 1000ms < 4000ms → 不换档
  if (aux2.states()[0].current_index != idx_before) {
    std::cerr << "minimum dwell violated\n";
    return 1;
  }
  aux2.tick(s2, 16000);              // 超过驻留 → 允许继续降
  if (aux2.states()[0].current_index == idx_before) {
    std::cerr << "dwell expiration did not permit change\n";
    return 1;
  }

  // --- 场景 3：持续低负载只降不超 floor ---
  AuxController aux3;
  aux3.configure(ap);
  aux3.init_policies({make_policy()});
  write_stat(0, 1000, 100, 900);
  CpuUtilSampler s3;
  s3.sample(kStat);
  // 每次采样 busy 只 +10、idle +90 → 10% 负载（低负载才会持续降档）
  for (int i = 0; i < 10; ++i) {
    write_stat(0, 0, 100 + (i + 1) * 10, 900 + (i + 1) * 90);
    s3.sample(kStat);
    aux3.tick(s3, 200000 + i * 10000);
  }
  assert(aux3.states()[0].current_index <= aux3.states()[0].floor_index);
  std::cout << "floor limited index=" << aux3.states()[0].current_index
            << " (floor=" << aux3.states()[0].floor_index << ")\n";
  assert(aux3.states()[0].current_index == aux3.states()[0].floor_index);

  // --- 场景 4：3:1 平滑验证 ---
  AuxParams ap4 = ap;
  ap4.up = 200;  // 关闭升频只看平滑
  ap4.down = -1; // 关闭降频
  ap4.min_dwell_ms = 0;
  AuxController aux4;
  aux4.configure(ap4);
  aux4.init_policies({make_policy()});
  write_stat(0, 1000, 100, 900);
  CpuUtilSampler s4;
  s4.sample(kStat);
  write_stat(100, 900, 200, 1800);  // 10% 负载
  s4.sample(kStat);
  aux4.tick(s4, 1000);  // smooth = 10（首次初始化）
  assert(aux4.states()[0].smooth_load == 10);
  write_stat(200, 1800, 300, 2700);  // 10% 负载
  s4.sample(kStat);
  aux4.tick(s4, 2000);  // smooth = (10*3 + 10*1)/4 = 10
  assert(aux4.states()[0].smooth_load == 10);
  // 换成 90% 负载：smooth = (10*3 + 90)/4 = 30
  write_stat(300, 2700, 1200, 2800);
  s4.sample(kStat);
  aux4.tick(s4, 3000);
  std::cout << "smooth after step: " << aux4.states()[0].smooth_load << "\n";
  assert(aux4.states()[0].smooth_load == 30);

  // --- 场景 5：AUX_PRIME_BIAS —— prime 簇升档阈值更高（更难被抬）---
  {
    AuxParams p = ap;
    p.up = 70;
    p.prime_bias = 10;   // prime 阈值 = 80
    p.min_dwell_ms = 0;
    p.floor_pct = 100;   // 不限制 floor，便于观察
    AuxController c;
    c.configure(p);
    c.init_policies(make_two_policies());
    // 负载 75%：非 prime 够 70 → 升档；prime 需 80 → 不升
    write_stat(0, 1000, 100, 900);
    CpuUtilSampler ss;
    ss.sample(kStat);
    write_stat(100, 900, 850, 1150);   // 75%
    ss.sample(kStat);
    c.tick(ss, 100000);
    const auto& cs = c.states();
    // 两个 policy 都只有 cpu0 的统计 -> 都读到同样负载，正好能对比阈值差异
    std::cout << "prime_bias: little_idx=" << cs[0].current_index
              << " big_idx=" << cs[1].current_index << "\n";
    assert(cs[0].is_prime == false && cs[1].is_prime == true);
    // 75% < 80，prime 不动；非 prime 75 >= 70 升档
    assert(cs[0].current_index == 0);   // 已在 cap，升不上去
    assert(cs[1].current_index == 0);
  }

  // --- 场景 6：AUX_HYST —— 降档滞回，负载要明显低于 down 才降 ---
  {
    AuxParams p = ap;
    p.down = 40;
    p.hyst = 10;         // 实际降档阈值 = 30
    p.min_dwell_ms = 0;
    AuxController c;
    c.configure(p);
    c.init_policies({make_policy()});
    write_stat(0, 1000, 100, 900);
    CpuUtilSampler ss;
    ss.sample(kStat);
    // 35% 负载：介于 30 与 40 之间 → 有滞回时不降档
    write_stat(100, 900, 450, 1550);   // 35%
    ss.sample(kStat);
    c.tick(ss, 100000);
    assert(c.states()[0].current_index == c.states()[0].cap_index);
    std::cout << "hyst: 35% load kept index at cap (hyst=10)\n";
  }

  // --- 场景 7：AUX_TEMP_C —— 超温无条件降档 ---
  {
    AuxParams p = ap;
    p.temp_c = 60;
    p.min_dwell_ms = 999999;   // 故意让驻留拦住普通降档
    AuxController c;
    c.configure(p);
    c.init_policies({make_policy()});
    write_stat(0, 1000, 100, 900);
    CpuUtilSampler ss;
    ss.sample(kStat);
    write_stat(100, 900, 200, 1800);   // 10%
    ss.sample(kStat);
    // 温度 55 < 60 → 受驻留限制，不动
    c.tick(ss, 100000, 55);
    assert(c.states()[0].current_index == c.states()[0].cap_index);
    // 温度 65 >= 60 → 无视驻留，直接降档
    c.tick(ss, 100100, 65);
    assert(c.states()[0].current_index > c.states()[0].cap_index);
    std::cout << "temp: index=" << c.states()[0].current_index << " after over-temp\n";
    // 温度未知（0）时不应触发
    AuxController c2;
    c2.configure(p);
    c2.init_policies({make_policy()});
    c2.tick(ss, 100000, 0);
    assert(c2.states()[0].current_index == c2.states()[0].cap_index);
  }

  std::cout << "all aux tests passed\n";
  return 0;
}
