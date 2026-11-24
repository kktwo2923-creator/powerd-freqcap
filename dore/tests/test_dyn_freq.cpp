// P1（限频矩阵）+ P5（AUX 动态调频）回归测试。
//
// 守的坑：
//   1. 限频只有"场景 -> 一个百分比"，做不到按簇分档，也控制不了"游戏态要不要参与"；
//   2. 负载反馈缺失：高负载时只能等下一个人工配置，频率不会自己再压一点；
//   3. AUX 只写 scaling_max_freq，min 永远是厂商值 —— 上限被限死了但下限还在顶上，
//      频率区间不收敛；且换档是整档跳变（200~400MHz），没有速率限制；
//   4. schedstat 采样口径（rq_cpu_time Δ / 墙上时间）算错会把负载判成 0 或 100。
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "aux_controller.hpp"
#include "planner.hpp"
#include "soc_profile.hpp"
#include "adaptive_band.hpp"
#include "sampler.hpp"
#include "scene_limiter.hpp"

using namespace powerd;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

CpuPolicy mk(const std::string& name, std::vector<int> cpus, std::vector<long> freqs) {
  CpuPolicy p;
  p.name = name;
  p.cpus = cpus;
  p.freqs = freqs;
  p.hardware_max = freqs.front();
  p.hardware_min = freqs.back();
  p.valid = true;
  return p;
}

// /proc/stat 片段：busy = user + sys，idle 单独给
void snapshot(const char* path, long user, long sys, long idle) {
  std::ofstream f(path);
  f << "cpu0 " << user << " 0 " << sys << " " << idle << " 0 0 0 0\n";
  f << "cpu4 " << user << " 0 " << sys << " " << idle << " 0 0 0 0\n";
}

}  // namespace

int main() {
  const char* stat_path = "/tmp/powerd-dyn-stat";
  const std::vector<long> f_cpu = {2000000, 1800000, 1600000, 1400000, 1200000, 600000};
  const std::vector<CpuPolicy> two = {mk("policy0", {0}, {1800000, 1600000, 1400000, 1200000}),
                                     mk("policy7", {4}, f_cpu)};

  // ---- 1) P1：按簇分档（min(场景百分比, 簇档位)）----
  {
    SceneLimiterParams sp;
    sp.enabled = true;
    sp.camera_pct = 80;
    sp.little_pct = 60;   // 小核天花板 60%
    sp.prime_pct = 0;     // 大核不额外限制
    sp.min_dwell_sec = 0;
    sp.dyn = false;
    SceneLimiter sl;
    sl.configure(sp);
    sl.init_policies(two);
    sl.observe("com.android.camera", 0);
    auto caps = sl.caps();
    check(caps.size() == 2, "caps 数量");
    check(caps[0].pct == 60, "小核应取 min(80, 60) = 60，实际 " + std::to_string(caps[0].pct));
    check(caps[1].pct == 80, "大核不额外限制 -> 场景 80，实际 " + std::to_string(caps[1].pct));

    // 簇档位比场景更松时以场景为准
    SceneLimiterParams sp2 = sp;
    sp2.little_pct = 100;
    SceneLimiter sl2;
    sl2.configure(sp2);
    sl2.init_policies(two);
    sl2.observe("com.android.camera", 0);
    check(sl2.caps()[0].pct == 80, "簇档位 100 时以场景 80 为准，实际 " +
                                       std::to_string(sl2.caps()[0].pct));
  }

  // ---- 2) P1：作用域（in_apps / in_games）----
  {
    SceneLimiterParams sp;
    sp.enabled = true;
    sp.media_pct = 60;
    sp.min_dwell_sec = 0;
    sp.dyn = false;
    sp.in_apps = true;
    sp.in_games = false;
    SceneLimiter sl;
    sl.configure(sp);
    sl.init_policies(two);
    sl.observe("com.media.video", 0);
    check(sl.caps()[0].active, "应用态应在作用域内");
    sl.set_in_game(true);
    auto g = sl.caps();
    check(!g[0].active && g[0].pct == 100, "游戏态默认不参与限频（in_games=0），pct=" +
                                               std::to_string(g[0].pct));
    sl.set_in_game(false);
    check(sl.caps()[0].active, "回到应用态应重新生效");

    // in_apps=0：应用态也不限
    SceneLimiterParams only_games = sp;
    only_games.in_apps = false;
    only_games.in_games = true;
    SceneLimiter sg;
    sg.configure(only_games);
    sg.init_policies(two);
    sg.observe("com.media.video", 0);
    check(!sg.caps()[0].active, "in_apps=0 时应用态不限频");
    sg.set_in_game(true);
    check(sg.caps()[0].active, "in_games=1 时游戏态生效");
  }

  // ---- 3) P1：负载动态收紧 / 放松 / 下限 ----
  {
    SceneLimiterParams sp;
    sp.enabled = true;
    sp.media_pct = 80;
    sp.min_dwell_sec = 0;
    sp.dyn = true;
    sp.dyn_high = 80;
    sp.dyn_low = 40;
    sp.dyn_step = 10;
    sp.dyn_floor_pct = 30;
    sp.dyn_interval_ms = 0;   // 测试里每轮都允许调整
    SceneLimiter sl;
    sl.configure(sp);
    sl.init_policies(two);
    sl.observe("com.media.video", 0);
    check(sl.caps()[0].pct == 80, "初始应等于场景百分比");

    CpuUtilSampler s;
    snapshot(stat_path, 0, 0, 1000);
    s.sample(stat_path);
    snapshot(stat_path, 900, 0, 1000);   // 高负载：900/(900+0) ≈ 100%
    s.sample(stat_path);
    sl.update_load(s, 1000);
    check(sl.dyn_offset(0) == 10, "高负载应收紧 10%，实际 " + std::to_string(sl.dyn_offset(0)));
    check(sl.caps()[0].pct == 70, "上限应降到 70%，实际 " + std::to_string(sl.caps()[0].pct));

    for (int i = 1; i <= 10; ++i) {
      snapshot(stat_path, 900 * (i + 1), 0, 1000);
      s.sample(stat_path);
      sl.update_load(s, 1000 + i * 1000);
    }
    check(sl.caps()[0].pct == 30, "收紧应停在下限 30%，实际 " +
                                      std::to_string(sl.caps()[0].pct));

    // 负载回落 -> 逐步放回场景百分比
    long t = 20000;
    long base_idle = 20000;
    for (int i = 1; i <= 12; ++i) {
      snapshot(stat_path, base_idle, 0, base_idle + 9000 * i);
      s.sample(stat_path);
      sl.update_load(s, t);
      t += 1000;
    }
    check(sl.dyn_offset(0) == 0, "低负载应把偏移放回 0，实际 " +
                                     std::to_string(sl.dyn_offset(0)));
    check(sl.caps()[0].pct == 80, "上限应回到 80%，实际 " + std::to_string(sl.caps()[0].pct));
  }

  // ---- 4) P1：/proc/schedstat 解析与负载口径 ----
  {
    std::map<int, uint64_t> busy;
    const std::string text =
        "version 15\n"
        "timestamp 123456789\n"
        "cpu0 1 2 3 4 5 1000000000 777 888 9\n"
        "cpu4 1 2 3 4 5 4000000000 777 888 9\n";
    check(parse_schedstat(text, &busy), "parse_schedstat 应成功");
    check(busy.size() == 2 && busy[0] == 1000000000ULL && busy[4] == 4000000000ULL,
          "schedstat 应取第 7 个字段 rq_cpu_time");

    const std::string p1 = "/tmp/powerd-schedstat1";
    const std::string p2 = "/tmp/powerd-schedstat2";
    {
      std::ofstream f(p1);
      f << "cpu0 0 0 0 0 0 0 0 0 0\ncpu4 0 0 0 0 0 0 0 0 0\n";
    }
    {
      std::ofstream f(p2);
      // 各跑 0.5s：2 个 cpu 在 1000ms 窗口里共忙 1s -> 50%
      f << "cpu0 0 0 0 0 0 500000000 0 0 0\ncpu4 0 0 0 0 0 500000000 0 0 0\n";
    }
    SchedStatCpuSampler sched;
    check(sched.sample(p1), "首次采样建基准");
    check(sched.policy_load(mk("policy0", {0}, {1000000, 500000})) == -1,
          "只有一份采样时负载未知（-1）");
    check(sched.sample(p2), "第二次采样");
    sched.debug_set_wall(1000, 2000);   // 注入 1000ms 窗口
    const int load = sched.policy_load(mk("policy0", {0, 4}, {1000000, 500000}));
    check(load == 50, "schedstat 负载应为 50%，实际 " + std::to_string(load));
  }

  // ---- 5) P5：AUX 速率限制（不整档跳变）----
  {
    AuxParams ap;
    ap.enabled = true;
    ap.up = 80;
    ap.down = 30;
    ap.step_up = 1;
    ap.step_down = 1;
    ap.hyst = 0;
    ap.min_dwell_ms = 0;
    ap.sample_ms = 1000;
    ap.ramp_up_mhz = 200;     // 每秒最多 200MHz
    ap.ramp_down_mhz = 100;
    ap.dyn_min = false;
    AuxController aux;
    aux.configure(ap);
    aux.init_policies({mk("policy7", {4}, f_cpu)});
    aux.set_policy_tops({});
    CpuUtilSampler s;
    snapshot(stat_path, 0, 0, 1000);
    s.sample(stat_path);
    snapshot(stat_path, 950, 0, 1000);    // 高负载 -> 应升档
    s.sample(stat_path);
    aux.tick(s, 1000, 0);
    const auto after1 = aux.targets();
    check(!after1.empty(), "AUX 应产出目标");
    // 初始 2000000，目标 2000000（cap）；高负载不会超过硬件最高，先验证降速方向
    check(after1[0].target_max == 2000000, "高负载应保持在硬件最高，实际 " +
                                              std::to_string(after1[0].target_max));

    // 低负载 -> 逐档下降，但每秒最多降 100MHz
    long t = 2000;
    long idle = 1000;
    snapshot(stat_path, 1000, 0, 9000);
    s.sample(stat_path);
    // 3:1 平滑需要几轮才能把"高负载"降到降档阈值以下，这里跑 14 轮
    for (int i = 0; i < 14; ++i) {
      idle += 9000;
      snapshot(stat_path, 1000, 0, idle);
      s.sample(stat_path);
      aux.tick(s, t, 0);
      t += 1000;
    }
    const auto tg = aux.targets();
    check(tg[0].target_max <= 2000000 - 700000, "14 秒低负载应降下来（速率限制 100MHz/s，实际 "
                                                    + std::to_string(tg[0].target_max) + "）");
    check(tg[0].target_max >= 600000, "不应低于硬件最低，实际 " + std::to_string(tg[0].target_max));
  }

  // ---- 6) P5：动态下限（按簇比例，min ≤ max）----
  {
    AuxParams ap;
    ap.enabled = true;
    ap.up = 90;
    ap.down = 10;
    ap.min_dwell_ms = 0;
    ap.sample_ms = 1000;
    ap.ramp_up_mhz = 5000;
    ap.ramp_down_mhz = 5000;
    ap.dyn_min = true;
    ap.min_ratio_prime = 50;
    ap.min_ratio_little = 80;
    AuxController aux;
    aux.configure(ap);
    aux.init_policies(two);   // policy0 小核(1800000) / policy7 大核(2000000)
    CpuUtilSampler s;
    snapshot(stat_path, 0, 0, 1000);
    s.sample(stat_path);
    snapshot(stat_path, 100, 0, 1000);
    s.sample(stat_path);
    aux.tick(s, 1000, 0);
    const auto tg = aux.targets();
    check(tg.size() == 2, "两个 policy");
    const long max0 = tg[0].target_max;
    const long min0 = tg[0].target_min;
    check(min0 > 0 && min0 <= max0, "小核应给出 min>0 且 min<=max（" + std::to_string(min0) +
                                        " <= " + std::to_string(max0) + "）");
    check(min0 == max0 * 80 / 100, "小核 min 应用 AUX_MIN_RATIO_LITTLE=80%，实际 " +
                                       std::to_string(min0) + " / max " + std::to_string(max0));
    const long max1 = tg[1].target_max;
    const long min1 = tg[1].target_min;
    check(min1 == max1 * 50 / 100, "大核 min 应用 AUX_MIN_RATIO_PRIME=50%，实际 " +
                                       std::to_string(min1) + " / max " + std::to_string(max1));

    // 关掉 dyn_min：不再产出 min
    AuxParams off = ap;
    off.dyn_min = false;
    AuxController aux2;
    aux2.configure(off);
    aux2.init_policies(two);
    aux2.tick(s, 1000, 0);
    check(aux2.targets()[0].target_min == 0, "AUX_DYN_MIN=0 时不写 min");

    // reset 后 applied 清空，min 归零
    aux.reset_to_hardware_max();
    check(aux.states()[0].applied == 0 && aux.states()[0].target_min == 0,
          "reset 应清空 applied 与动态下限");
  }

  // ---- 7) P5：升频也受速率限制（不会从最低一档跳到最高）----
  {
    AuxParams ap;
    ap.enabled = true;
    ap.up = 50;
    ap.down = 20;
    ap.min_dwell_ms = 0;
    ap.sample_ms = 1000;
    ap.ramp_up_mhz = 100;
    ap.ramp_down_mhz = 100;
    ap.dyn_min = false;
    AuxController aux;
    aux.configure(ap);
    aux.init_policies({mk("policy7", {4}, f_cpu)});
    CpuUtilSampler s;
    // 先低负载跑到低档
    long idle = 1000;
    snapshot(stat_path, 0, 0, 1000);
    s.sample(stat_path);
    long t = 1000;
    for (int i = 0; i < 6; ++i) {
      idle += 9000;
      snapshot(stat_path, 1000, 0, idle);
      s.sample(stat_path);
      aux.tick(s, t, 0);
      t += 1000;
    }
    const long low = aux.targets()[0].target_max;
    check(low < 2000000, "应先降到低档，实际 " + std::to_string(low));
    // 高负载：每秒最多升 100MHz
    long busy = 2000;
    snapshot(stat_path, busy, 0, 1000);
    s.sample(stat_path);
    for (int i = 0; i < 5; ++i) {
      busy += 9000;
      snapshot(stat_path, busy, 0, 1000);
      s.sample(stat_path);
      aux.tick(s, t, 0);
      t += 1000;
    }
    const long up = aux.targets()[0].target_max;
    check(up - low <= 5 * 100000 + 200000,
          "5 秒最多升 ~500MHz（实际 " + std::to_string(low) + " -> " + std::to_string(up) + "）");
  }

  // ---- 8) AUX 对齐 Scene：负载 -> 封顶百分比（连续映射）----
  {
    AuxParams ap;
    ap.enabled = true;
    ap.min_dwell_ms = 0;
    ap.sample_ms = 1000;
    ap.ramp_up_mhz = 100000;   // 够快，避免速率限制干扰映射断言
    ap.ramp_down_mhz = 100000;
    ap.dyn_min = false;
    ap.scene_mode = true;
    ap.load_low = 35; ap.load_mid = 60; ap.load_high = 85;
    ap.pct_low = 45; ap.pct_mid = 70; ap.pct_high = 100;
    AuxController aux;
    aux.configure(ap);
    aux.init_policies({mk("policy7", {4}, f_cpu)});   // hw 2000000
    CpuUtilSampler s;
    snapshot(stat_path, 0, 0, 1000);
    s.sample(stat_path);

    auto feed = [&](long busy, long idle, long t) {
      snapshot(stat_path, busy, 0, idle);
      s.sample(stat_path);
      aux.tick(s, t, 0);
    };
    // 高负载 ~95% -> pct_high=100 -> 目标≈封顶 2000000
    for (int i = 0; i < 6; ++i) feed(1000 + i * 9000, 1000, 1000 + i * 1000);
    check(aux.targets()[0].target_max >= 1800000,
          "高负载应贴到封顶，实际 " + std::to_string(aux.targets()[0].target_max));

    // 低负载 ~5% -> pct_low=45 -> 目标≈900000
    for (int i = 0; i < 12; ++i) feed(1000, 1000 + i * 9000, 20000 + i * 1000);
    const long low = aux.targets()[0].target_max;
    check(low <= 1200000 && low >= 600000,
          "低负载目标应落到封顶的 45% 附近（600k~1.2M），实际 " + std::to_string(low));
  }

  // ---- 9) AUX scene 模式：目标不得超过 CPU_PCT_*（封顶）----
  {
    AuxParams ap;
    ap.enabled = true;
    ap.min_dwell_ms = 0;
    ap.sample_ms = 1000;
    ap.ramp_up_mhz = 100000;
    ap.dyn_min = false;
    ap.scene_mode = true;
    AuxController aux;
    aux.configure(ap);
    aux.init_policies({mk("policy7", {4}, f_cpu)});
    aux.set_policy_tops({{"policy7", 1400000}});   // 日用封顶 70%
    aux.init_policies({mk("policy7", {4}, f_cpu)});
    CpuUtilSampler s;
    snapshot(stat_path, 0, 0, 1000);
    s.sample(stat_path);
    for (int i = 0; i < 8; ++i) {
      snapshot(stat_path, 1000 + i * 9000, 0, 1000);
      s.sample(stat_path);
      aux.tick(s, 1000 + i * 1000, 0);
    }
    check(aux.targets()[0].target_max <= 1400000,
          "AUX 目标不得越过日用封顶，实际 " + std::to_string(aux.targets()[0].target_max));
  }

  // ---- 10) min 只抬不压（AUX_MIN_FLOOR_ONLY 的写入器）----
  {
    const std::string root = "/tmp/powerd-minfloor-cpufreq";
    { const int rc = ::system(("rm -rf " + root + " && mkdir -p " + root + "/policy7").c_str()); (void)rc; }
    {
      std::ofstream f(root + "/policy7/scaling_min_freq");
      f << "800000\n";
    }
    {
      std::ofstream f(root + "/policy7/scaling_max_freq");
      f << "2000000\n";
    }
    SysfsExecutor ex(false, root);
    check(ex.write_min_if_higher("policy7", 600000), "目标低于当前 min 时应跳过且返回成功");
    check(read_long_file(root + "/policy7/scaling_min_freq") == 800000,
          "不得把 min 压回去（实际 " + std::to_string(read_long_file(root + "/policy7/scaling_min_freq")) + "）");
    check(ex.write_min_if_higher("policy7", 1000000), "目标高于当前 min 时应写入");
    check(read_long_file(root + "/policy7/scaling_min_freq") == 1000000,
          "应抬到 1000000，实际 " + std::to_string(read_long_file(root + "/policy7/scaling_min_freq")));
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
  }

  // ---- 11) profile 每簇下限（XL 甜点下沿）解析 ----
  {
    const std::string path = "/tmp/powerd-profile-floor.toml";
    {
      std::ofstream f(path);
      f << "[soc]\n"
        << "soc = \"SM8850\"\n"
        << "aliases = [\"SM8850\"]\n"
        << "[policy.policy6]\n"
        << "soft_limit = 4396800\n"
        << "floor = 1747200\n"
        << "[policy.policy0]\n"
        << "soft_limit = 2611200\n";   // 没有 floor -> 0
    }
    const auto prof = load_profile_file(path);
    check(prof.loaded, "profile 应加载成功");
    const auto* p6 = prof.policy("policy6");
    check(p6 != nullptr && p6->floor == 1747200,
          "policy6 的 floor 应为 1747200");
    check(p6 != nullptr && p6->soft_limit == 4396800, "policy6 的 soft_limit 应保留");
    const auto* p0 = prof.policy("policy0");
    check(p0 != nullptr && p0->floor == 0, "没写 floor 的簇应为 0（不限制）");
    check(p0 != nullptr && p0->soft_limit == 2611200, "policy0 上限应为 2611200（甜点上沿）");
  }

  // ---- 12) 甜点档自适应：学上限百分比 ----
  {
    BandCalibrator cal;
    cal.configure(1, 2, 50, 90, 75, 0.6);   // 1s 窗口 / 每步 2% / 50~90 / 60% 贴上限
    check(cal.soft_pct() == 72, "初始应为 72%（profile 默认）");
    // 贴上限（hw 2.0G × 72% = 1.44G）+ 无热事件 -> 升一档
    long now = 1000;
    cal.tick(now);                            // 建立基准
    for (int i = 0; i < 10; ++i) cal.observe(50, 1440000, 2000000, false, 1000);
    now += 1500;
    check(cal.tick(now), "窗口到期且全程贴上限 -> 应触发一次调整");
    check(cal.soft_pct() == 74, "无热事件应上调到 74%，实际 " + std::to_string(cal.soft_pct()));

    // 继续贴上限 + 有热事件 -> 降一档（回到 72%）
    for (int i = 0; i < 10; ++i) cal.observe(50, 1480000, 2000000, true, 1000);
    now += 1500;
    check(cal.tick(now), "有热事件 -> 应触发下调");
    check(cal.soft_pct() == 72, "有热事件应下调到 72%，实际 " + std::to_string(cal.soft_pct()));

    // 大部分时间不贴上限 -> 不动
    const int before = cal.soft_pct();
    for (int i = 0; i < 10; ++i) cal.observe(20, 800000, 2000000, false, 1000);
    now += 1500;
    cal.tick(now);
    check(cal.soft_pct() == before, "没被上限约束时不应调整，实际 " + std::to_string(cal.soft_pct()));

    // 连续上调到上限就夹住
    for (int i = 0; i < 20; ++i) {
      for (int k = 0; k < 10; ++k) cal.observe(60, 2000000, 2000000, false, 1000);
      now += 1500;
      cal.tick(now);
    }
    check(cal.soft_pct() == 90, "上限应夹在 90%，实际 " + std::to_string(cal.soft_pct()));

    // 落盘 / 读回
    const std::string path = "/tmp/powerd-band-learned.conf";
    check(cal.save_to(path), "应能保存学到的值");
    BandCalibrator cal2;
    cal2.configure(1, 2, 50, 90, 75, 0.6);
    check(cal2.load_from(path), "应能读回学到的值");
    check(cal2.soft_pct() == 90, "读回后应仍是 90%，实际 " + std::to_string(cal2.soft_pct()));
    { const int rc = ::system(("rm -f " + path).c_str()); (void)rc; }
  }

  if (g_fail == 0) std::printf("dyn_freq_tests: OK\n");
  else std::printf("dyn_freq_tests: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
