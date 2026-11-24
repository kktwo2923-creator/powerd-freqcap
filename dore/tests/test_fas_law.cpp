// FAS 帧时间闭环回归测试（对齐 fas-rs 4.9.1 的控制律）。
//
// 守的坑（都是"看着像生效，其实整条链路哑火"的那类）：
//   1. control 的单位：fas-rs 用 (nanos − 1s) × kp 得 kHz；写成 (ms − 预算) × kp × 1000
//      会小 6 个数量级，控制量永远不足 1kHz，档位一动不动。
//   2. margin 必须按 target/60 缩放，60fps 的 1fps 余量在 120fps 下是 2fps。
//   3. util 门限必须真的能压住频率；jank 时又必须忽略它。
//   4. 温控是渐进项（每秒 ±0.1fps），不是"一超阈值就掉到底档"。
//   5. 簇间防倒挂：无 extra policy 时各簇限制在 max ±100MHz。
#include <cmath>
#include <cstdio>
#include <sstream>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>

#include "config.hpp"
#include "sampler.hpp"
#include "planner.hpp"
#include "scene_like_controller.hpp"
#include "thread_util.hpp"

using namespace powerd;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

struct Cfg final : ConfigLike {
  ConfigLoader c;
  Cfg() { c.load_defaults(); }
  bool has(const std::string& k) const override { return c.has(k); }
  long get_long(const std::string& k, long d) const override { return c.get_long(k, d); }
  double get_double(const std::string& k, double d) const override { return c.get_double(k, d); }
  bool get_bool(const std::string& k, bool d) const override { return c.get_bool(k, d); }
  std::string get_str(const std::string& k, const std::string& d) const override {
    return c.get_str(k, d);
  }
  void set(const std::string& kv) { c.apply_override(kv); }
};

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

// FAS 默认关（由 APP 开关控制），所有控制律用例都要先打开
Cfg fas_cfg() {
  Cfg c;
  c.set("FAS_CONTROL_ENABLED=1");
  return c;
}

SceneLikeParams law_params(const std::string& target = "60") {
  Cfg cfg = fas_cfg();
  cfg.set("FAS_TARGET_FPS=" + target);
  cfg.set("FAS_MARGIN_BASE=3");
  return build_fas_params(cfg);
}

std::vector<long> f4() { return {1800000, 1600000, 1400000, 1200000}; }

}  // namespace

int main() {
  // 无采样的 sampler：policy_load() 返回 -1，闭环路径本来也不用簇负载
  CpuUtilSampler none;

  // ---- 1) 默认参数落地 ----
  {
    Cfg cfg;
    const SceneLikeParams p = build_fas_params(cfg);
    check(std::fabs(p.kp - 0.0003) < 1e-12, "FAS_KP 默认 0.0003");
    check(p.margin_base == 0.0, "FAS_MARGIN_BASE 默认 0");
    check(p.util_low == 0.10 && p.util_mid == 0.55 && p.util_high == 0.65, "util 三档阈值");
    check(p.util_gate, "FAS_UTIL_GATE 默认开");
    check(p.jank_ms == 1000, "FAS_JANK_MS 默认 1000");
    check(p.cluster_spread_mhz == 100, "FAS_CLUSTER_SPREAD_MHZ 默认 100");
    check(!p.enabled, "FAS_CONTROL_ENABLED 默认关闭（由 APP 开关控制）");
    check(!p.fas_law(), "FAS_TARGET_FPS=0 时不走帧时间闭环（回退负载步进）");
  }

  // ---- 2) 目标帧率键：单值 / 多档 ----
  {
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS=60");
    auto p = build_fas_params(cfg);
    check(p.fas_law() && p.target_fps == 60.0 && p.target_levels.empty(), "单值目标帧率");

    cfg.set("FAS_TARGET_FPS=60,90,120");
    p = build_fas_params(cfg);
    check(p.fas_law() && p.target_levels.size() == 3, "FAS_TARGET_FPS 逗号数组 → 多档");
    check(p.target_levels.front() == 60.0 && p.target_levels.back() == 120.0, "档位升序");

    cfg.set("FAS_TARGET_FPS_LEVELS=60 90 144");
    p = build_fas_params(cfg);
    check(p.target_levels.size() == 3 && p.target_levels.back() == 144.0,
          "FAS_TARGET_FPS_LEVELS 覆盖单值且支持空格分隔");
  }

  // ---- 3) 帧率富余 → 降档；掉帧 → 升档（control 单位必须是 kHz 量级）----
  {
    SceneLikeController c;
    c.configure(law_params("60"));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c.tick(none, 1000, 120.0, 30.0);   // 目标 60 / 实测 120，margin=3 → adjusted 57
    const auto& st = c.states()[0];
    // margin=3 → adjusted=57；control = (8.333ms × 57 − 1000) × 300 = −157,500 kHz
    check(std::abs(st.control_khz + 157500) <= 1500,
          "帧时间误差换算应为 kHz 量级，实际 " + std::to_string(st.control_khz) + "kHz");
    check(st.current_index == 1, "帧率富余应降档到 1600000，实际档位 " +
                                    std::to_string(st.current_index));
    check(c.targets()[0].target_max == 1600000, "输出频率跟档位一致");

    c.tick(none, 2000, 30.0, 30.0);    // 掉帧：frame=33.3ms → control=+289,800
    check(st.control_khz > 200000, "掉帧时控制量应为正且足够大，实际 " +
                                      std::to_string(st.control_khz));
    check(st.current_index == 0, "掉帧应升回最高档，实际 " + std::to_string(st.current_index));
  }

  // ---- 4) 无 fps 观测时不动档位（否则"没数据"会被当成"刚好达标"）----
  {
    SceneLikeController c;
    c.configure(law_params("60"));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c.tick(none, 1000, 0.0, 30.0);
    check(c.states()[0].current_index == 0, "无 fps 不应换档");
    check(c.states()[0].control_khz == 0, "无 fps 时控制量为 0");
    check(c.states()[0].jank, "无 fps 标记为 jank");
  }

  // ---- 5) util 门限：min(cur + control, cur × util / 0.5) ----
  {
    SceneLikeController c;
    c.configure(law_params("60"));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c.tick(none, 1000, 60.0, 30.0, 0.25);   // 非 jank、util=25%
    // base=1800000，control≈(16.67×57−1000)×300=−15,000；门限 1800000×0.25/0.5=900,000
    check(c.states()[0].want_freq <= 900000,
          "util 门限应把目标压到 900000 以内，实际 " + std::to_string(c.states()[0].want_freq));
    check(c.states()[0].current_index == 3, "util 25% 时应落到最低档，实际 " +
                                               std::to_string(c.states()[0].current_index));

    // 关掉门限：同样的观测只按帧时间微降
    SceneLikeParams off = law_params("60");
    off.util_gate = false;
    SceneLikeController c2;
    c2.configure(off);
    c2.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c2.tick(none, 1000, 60.0, 30.0, 0.25);
    // 关掉门限后只剩 −15,000kHz 的帧时间误差：不够跨 200MHz 的频点，
    // 最近邻吸附保持原档（旧的向下吸附会白掉一整档）
    check(c2.states()[0].current_index == 0,
          "关闭 util 门限后 15MHz 级误差不应换档，实际 " +
              std::to_string(c2.states()[0].current_index));
  }

  // ---- 6) jank 时忽略 util 门限 ----
  {
    SceneLikeController c;
    c.configure(law_params("60"));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c.tick(none, 1000, 30.0, 30.0, 0.25);   // fps 30 < 60−2 → jank
    check(c.states()[0].jank, "低帧率应判 jank");
    check(c.states()[0].current_index == 0, "jank 时不能因为 util 低而压频，实际 " +
                                               std::to_string(c.states()[0].current_index));
  }

  // ---- 7) margin 按 target/60 缩放 ----
  {
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS=120");
    cfg.set("FAS_MARGIN_BASE=1");   // 120fps 下 margin = 1×120/60 = 2fps
    SceneLikeController c;
    c.configure(build_fas_params(cfg));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c.tick(none, 1000, 120.0, 30.0);
    // adjusted = 120 − 2 = 118；control = (8.333×118 − 1000)×300 ≈ −5,000 kHz
    check(std::abs(c.states()[0].control_khz + 5000) <= 1200,
          "margin 缩放后控制量应≈−5000kHz，实际 " + std::to_string(c.states()[0].control_khz));
    check(std::fabs(c.states()[0].target_fps_now - 120.0) < 1e-9, "本轮目标帧率 120");
  }

  // ---- 8) 多档目标帧率匹配（fas-rs：取第一个 fps ≤ level+3 的档）----
  {
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS_LEVELS=60,90,120");
    SceneLikeController c;
    c.configure(build_fas_params(cfg));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});

    c.tick(none, 1000, 62.0, 30.0);
    check(std::fabs(c.states()[0].target_fps_now - 60.0) < 1e-9,
          "fps 62 → 60 档，实际 " + std::to_string(c.states()[0].target_fps_now));
    c.tick(none, 2000, 100.0, 30.0);
    check(std::fabs(c.states()[0].target_fps_now - 120.0) < 1e-9,
          "fps 100 不在 60/90 的 +3 窗口内 → 升到 120 档，实际 " +
              std::to_string(c.states()[0].target_fps_now));
    c.tick(none, 3000, 200.0, 30.0);
    check(std::fabs(c.states()[0].target_fps_now - 120.0) < 1e-9, "超最高档时取最后一档");

    // 低于最低档 10fps 以上视为无目标：本轮不动作
    SceneLikeController c2;
    c2.configure(build_fas_params(cfg));
    c2.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c2.tick(none, 1000, 45.0, 30.0);
    check(c2.states()[0].target_fps_now == 0.0, "fps 低于档位下限-10 → 无目标");
    check(c2.states()[0].current_index == 0 && c2.states()[0].control_khz == 0,
          "无目标时不换档、控制量为 0");
  }

  // ---- 9) 温控渐进：每秒 −0.1fps，clamp 到 FAS_TEMP_OFFSET_MIN ----
  {
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS=60");
    cfg.set("FAS_TEMP_C=90");
    cfg.set("FAS_TEMP_STEP=0.1");
    cfg.set("FAS_TEMP_OFFSET_MIN=-3");
    SceneLikeController c;
    c.configure(build_fas_params(cfg));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    // 95℃ 持续 11 秒（第一轮只建基准）
    for (int i = 0; i < 11; ++i) c.tick(none, 1000 + i * 1000, 60.0, 95.0);
    const double th = c.states()[0].thermal_offset;
    check(std::fabs(th + 0.1 * 10) < 1e-6, "温控应每秒 −0.1，11 秒后≈−1.0，实际 " +
                                              std::to_string(th));
    check(c.states()[0].forced_down, "超温应标记 forced_down");
    check(std::fabs(c.states()[0].target_fps_now - 60.0) < 1e-6,
          "档位匹配结果仍是 60（偏移单独记在 thermal_offset）");
    // 同一帧率下不超温的对照组：控制量必须明显更"松"
    SceneLikeController ref;
    ref.configure(build_fas_params(cfg));
    ref.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    for (int i = 0; i < 11; ++i) ref.tick(none, 1000 + i * 1000, 60.0, 60.0);
    check(c.states()[0].control_khz < ref.states()[0].control_khz - 3000,
          "温控偏移必须进入控制量：" + std::to_string(c.states()[0].control_khz) +
              "kHz vs 不超温 " + std::to_string(ref.states()[0].control_khz) + "kHz");
    check(ref.states()[0].control_khz > -1500 && ref.states()[0].control_khz < 1500,
          "60fps 打满 60fps 目标时控制量应≈0，实际 " +
              std::to_string(ref.states()[0].control_khz));
    for (int i = 0; i < 60; ++i) c.tick(none, 12000 + i * 1000, 60.0, 95.0);
    check(std::fabs(c.states()[0].thermal_offset + 3.0) < 1e-6,
          "温控偏移应被 clamp 在 −3，实际 " + std::to_string(c.states()[0].thermal_offset));
    // 温度回落 → 偏移回升到 0
    for (int i = 0; i < 40; ++i) c.tick(none, 80000 + i * 1000, 60.0, 60.0);
    check(std::fabs(c.states()[0].thermal_offset) < 1e-6,
          "温度回落应回到 0，实际 " + std::to_string(c.states()[0].thermal_offset));
  }

  // ---- 10) util 反馈偏移：≤0.10 归零、≤0.55 −0.1、≥0.65 +0.1 ----
  {
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS=60");
    SceneLikeController c;
    c.configure(build_fas_params(cfg));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    long t = 1000;
    for (int i = 0; i < 6; ++i, t += 1000) c.tick(none, t, 60.0, 30.0, 0.30);  // mid → −0.1/s
    check(c.states()[0].util_offset < -0.4, "util≤0.55 应累计负偏移，实际 " +
                                                std::to_string(c.states()[0].util_offset));
    const double before = c.states()[0].util_offset;
    c.tick(none, t, 60.0, 30.0, 0.05);   // ≤0.10 → 归零
    check(c.states()[0].util_offset == 0.0, "util≤0.10 应把偏移归零（之前 " +
                                                std::to_string(before) + "）");
  }

  // ---- 11) 簇间防倒挂（max ±100MHz）----
  {
    // 小簇顶到 2000000，大簇顶到 2800000：同一个控制量下两侧目标差 800MHz，
    // 小簇必须被 ±100MHz 约束抬到大簇目标 −100MHz（否则会被"倒挂"压到 1.9GHz 一带）
    const std::vector<long> small = {2000000, 1800000, 1600000, 1400000};
    const std::vector<long> big = {2800000, 2600000, 2400000, 2200000};
    SceneLikeController c;
    c.configure(law_params("60"));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, small), mk("policy7", {4, 5, 6, 7}, big)});
    c.tick(none, 1000, 60.0, 30.0);
    check(std::abs(c.states()[1].want_freq - 2785000) <= 1500,
          "大簇目标应等于自身积分目标，实际 " + std::to_string(c.states()[1].want_freq));
    check(std::abs(c.states()[0].want_freq - 2685000) <= 1500,
          "小簇目标应被抬到 大簇目标 −100MHz，实际 " + std::to_string(c.states()[0].want_freq));
    check(c.states()[0].current_index == 0, "小簇落到自身最高档（够不着约束值），实际 " +
                                               std::to_string(c.states()[0].current_index));

    SceneLikeParams no_spread = law_params("60");
    no_spread.cluster_spread_mhz = 0;
    SceneLikeController c2;
    c2.configure(no_spread);
    c2.init_policies({mk("policy0", {0, 1, 2, 3}, small), mk("policy7", {4, 5, 6, 7}, big)});
    c2.tick(none, 1000, 60.0, 30.0);
    check(std::abs(c2.states()[0].want_freq - 1985000) <= 1500,
          "关闭簇间约束后小簇保持自身目标，实际 " + std::to_string(c2.states()[0].want_freq));
  }

  // ---- 12) reset 回硬件最大并清偏移 ----
  {
    SceneLikeController c;
    c.configure(law_params("60"));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    c.tick(none, 1000, 120.0, 30.0);
    check(c.states()[0].current_index != 0, "先降档");
    c.reset_to_hardware_max();
    check(c.states()[0].current_index == 0, "reset 应回最高档");
    check(c.states()[0].thermal_offset == 0.0 && c.states()[0].util_offset == 0.0,
          "reset 应清空偏移");
    check(c.states()[0].jank == false, "reset 应清 jank 标记");
  }

  // ---- 14) 闭环仿真：频率跟到需求附近，摆动不超过一个频点档位 ----
  {
    const std::vector<long> freqs = {2800000, 2600000, 2400000, 2200000, 2000000,
                                     1800000, 1600000, 1400000, 1200000};
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS=60");
    cfg.set("FAS_MARGIN_BASE=1");
    SceneLikeController c;
    c.configure(build_fas_params(cfg));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, freqs)});

    // 简化被控对象：2.0GHz 以下按比例掉帧，之上被 vsync 卡在 60
    const double demand = 1500000.0;
    long lo_after = 1L << 40, hi_after = 0, last = 0;
    // 积分步长是 5MHz/轮（60fps 打满 60fps 目标时的下漂），走完 1.2GHz 需要上百轮
    for (int i = 0; i < 900; ++i) {
      const long applied = c.targets()[0].target_max;
      const double fps = 60.0 * std::min(1.0, static_cast<double>(applied) / demand);
      c.set_current_freqs({{"policy0", applied}});
      c.tick(none, 1000 + i * 1000, fps, 30.0);
      last = c.targets()[0].target_max;
      if (i >= 750) {
        lo_after = std::min(lo_after, last);
        hi_after = std::max(hi_after, last);
      }
    }
    check(hi_after - lo_after <= 200000,
          "收敛后摆动应不超过一个频点档位（200MHz），实际 " + std::to_string(lo_after) +
              "~" + std::to_string(hi_after));
    check(last >= 1400000 && last <= 1600000,
          "900 轮后应稳定在需求 1500000 附近，实际 " + std::to_string(last));
    check(last > freqs.back(), "闭环不得一路走到底档（实际 " + std::to_string(last) + "）");
  }

  // ---- 13) 线程级 util 采样 + 进程查找 + 最热线程所在 CPU（假 /proc 树）----
  {
    const std::string root = "/tmp/powerd-fake-proc";
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
    ::mkdir(root.c_str(), 0755);
    const std::string pid_dir = root + "/4242/task";
    ::mkdir((root + "/4242").c_str(), 0755);
    ::mkdir(pid_dir.c_str(), 0755);
    {
      std::ofstream f(root + "/4242/cmdline", std::ios::binary);
      f.write("com.test.game", 13);
      f.put('\0');
    }
    // /proc/<pid>/stat 布局：1 pid，2 comm，3 state … 14 utime，15 stime，39 processor
    auto stat_line = [](long utime, long stime, int cpu) {
      std::ostringstream os;
      os << "4242 (UnityMain) S 1 4242 4242 0 -1 4194560 100 0 0 0";
      os << " " << utime << " " << stime;          // 14 / 15
      for (int f = 16; f <= 38; ++f) os << " 0";   // 16..38
      os << " " << cpu;                            // 39 processor
      os << " 0 0 0\n";
      return os.str();
    };
    auto write_stat = [&](const std::string& path, long utime, long stime, int cpu) {
      std::ofstream f(path);
      f << stat_line(utime, stime, cpu);
    };
    auto mk_thread = [&](int tid) {
      ::mkdir((pid_dir + "/" + std::to_string(tid)).c_str(), 0755);
    };
    mk_thread(4242);
    mk_thread(4250);

    check(find_app_pid("com.test.game", root) == 4242, "find_app_pid 精确匹配主进程");
    check(find_app_pid("com.other", root) == -1, "find_app_pid 未命中返回 -1");

    ThreadUtilSampler s(root);
    s.set_pid(4242);
    write_stat(pid_dir + "/4242/stat", 10, 0, 7);
    write_stat(pid_dir + "/4250/stat", 100, 0, 2);
    s.update(1000);                                   // 建基准
    write_stat(pid_dir + "/4242/stat", 60, 0, 7);     // +50 ticks / 1s = 0.5 核
    write_stat(pid_dir + "/4250/stat", 100, 0, 2);    // 空转
    const double u = s.update(2000);
    check(std::fabs(u - 0.5) < 0.11, "最重线程利用率应≈0.5，实际 " + std::to_string(u));
    check(s.tracked_threads() == 2, "应跟踪 2 条线程");
    check(s.hottest_tid() == 4242, "最热线程应是最忙的那条，实际 " +
                                       std::to_string(s.hottest_tid()));
    check(s.hottest_cpu() == 7, "最热线程所在 CPU 应为 7（processor 字段），实际 " +
                                    std::to_string(s.hottest_cpu()));

    s.reset();
    check(s.pid() == -1 && s.update(3000) < 0, "没有 pid 时 util 未知（-1）");
    check(s.hottest_cpu() == -1, "没有 pid 时 hottest_cpu 未知（-1）");
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
  }

  // ---- 14) 闭环仿真：频率跟到需求附近，摆动不超过一个频点档位 ----
  {
    const std::vector<long> freqs = {2800000, 2600000, 2400000, 2200000, 2000000,
                                     1800000, 1600000, 1400000, 1200000};
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS=60");
    cfg.set("FAS_MARGIN_BASE=1");
    SceneLikeController c;
    c.configure(build_fas_params(cfg));
    c.init_policies({mk("policy0", {0, 1, 2, 3}, freqs)});

    // 简化被控对象：2.0GHz 以下按比例掉帧，之上被 vsync 卡在 60
    const double demand = 1500000.0;
    long lo_after = 1L << 40, hi_after = 0, last = 0;
    // 积分步长是 5MHz/轮（60fps 打满 60fps 目标时的下漂），走完 1.2GHz 需要上百轮
    for (int i = 0; i < 900; ++i) {
      const long applied = c.targets()[0].target_max;
      const double fps = 60.0 * std::min(1.0, static_cast<double>(applied) / demand);
      c.set_current_freqs({{"policy0", applied}});
      c.tick(none, 1000 + i * 1000, fps, 30.0);
      last = c.targets()[0].target_max;
      if (i >= 750) {
        lo_after = std::min(lo_after, last);
        hi_after = std::max(hi_after, last);
      }
    }
    check(hi_after - lo_after <= 200000,
          "收敛后摆动应不超过一个频点档位（200MHz），实际 " + std::to_string(lo_after) +
              "~" + std::to_string(hi_after));
    check(last >= 1400000 && last <= 1600000,
          "900 轮后应稳定在需求 1500000 附近，实际 " + std::to_string(last));
    check(last > freqs.back(), "闭环不得一路走到底档（实际 " + std::to_string(last) + "）");
  }

  // ---- 13) 线程级 util 采样 + 进程查找（假 /proc 树）----
  {
    const std::string root = "/tmp/powerd-fake-proc";
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
    ::mkdir(root.c_str(), 0755);
    const std::string pid_dir = root + "/4242/task";
    ::mkdir((root + "/4242").c_str(), 0755);
    ::mkdir(pid_dir.c_str(), 0755);
    {
      std::ofstream f(root + "/4242/cmdline", std::ios::binary);
      f.write("com.test.game", 13);
      f.put('\0');
    }
    auto write_stat = [&](const std::string& path, long utime, long stime) {
      std::ofstream f(path);
      f << "4242 (UnityMain) S 1 4242 4242 0 -1 4194560 100 0 0 0 0 " << utime << " " << stime
        << " 0 0 20 0 1 0 0 1000000 0 0\n";
    };
    auto mk_thread = [&](int tid) {
      ::mkdir((pid_dir + "/" + std::to_string(tid)).c_str(), 0755);
    };
    mk_thread(4242);
    mk_thread(4250);

    check(find_app_pid("com.test.game", root) == 4242, "find_app_pid 精确匹配主进程");
    check(find_app_pid("com.other", root) == -1, "find_app_pid 未命中返回 -1");

    ThreadUtilSampler s(root);
    s.set_pid(4242);
    write_stat(pid_dir + "/4242/stat", 10, 0);
    write_stat(pid_dir + "/4250/stat", 100, 0);
    s.update(1000);                                   // 建基准
    write_stat(pid_dir + "/4242/stat", 60, 0);        // +50 ticks / 1s = 0.5 核
    write_stat(pid_dir + "/4250/stat", 100, 0);       // 空转
    const double u = s.update(2000);
    check(std::fabs(u - 0.5) < 0.11, "最重线程利用率应≈0.5，实际 " + std::to_string(u));
    check(s.tracked_threads() == 2, "应跟踪 2 条线程");

    s.reset();
    check(s.pid() == -1 && s.update(3000) < 0, "没有 pid 时 util 未知（-1）");
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
  }

  // ---- 16) 关键簇 min=max 锁定（Scene/FAS 的 critical_policy 写入）----
  {
    const std::string root = "/tmp/powerd-fake-cpufreq";
    { const int rc = ::system(("rm -rf " + root + " && mkdir -p " + root + "/policy0").c_str()); (void)rc; }
    auto wr = [&](const std::string& node, long v) {
      std::ofstream f(root + "/policy0/" + node);
      f << v << "\n";
    };
    wr("scaling_min_freq", 300000);
    wr("scaling_max_freq", 2000000);
    SysfsExecutor ex(false, root);

    check(ex.lock_min_max("policy0", 1800000, 0, 2000000), "lock_min_max 应成功");
    check(read_long_file(root + "/policy0/scaling_max_freq") == 1800000, "max 应写成目标");
    check(read_long_file(root + "/policy0/scaling_min_freq") == 1800000,
          "min 应抬到目标（min=max），实际 " +
              std::to_string(read_long_file(root + "/policy0/scaling_min_freq")));

    // 目标低于当前 min：必须先把 min 降下来再写 max（内核 min ≤ max）
    check(ex.lock_min_max("policy0", 1400000, 0, 1800000), "lock_min_max 降档应成功");
    check(read_long_file(root + "/policy0/scaling_max_freq") == 1400000, "max 降到 1400000");
    check(read_long_file(root + "/policy0/scaling_min_freq") == 1400000, "min 跟到 1400000");

    // 释放：min 回硬件最低频，max 不动
    check(ex.restore_min_freq("policy0", 300000), "restore_min_freq 应成功");
    check(read_long_file(root + "/policy0/scaling_min_freq") == 300000, "min 回硬件最低频");
    check(read_long_file(root + "/policy0/scaling_max_freq") == 1400000, "max 不应被 restore 改动");

    // dry-run 不落盘
    SysfsExecutor dry(true, root);
    check(dry.lock_min_max("policy0", 1600000, 0, 1400000), "dry-run lock 返回成功");
    check(read_long_file(root + "/policy0/scaling_max_freq") == 1400000, "dry-run 不写节点");
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
  }

  // ---- 17) FAS 目标不得超过日用封顶（CPU_PCT_*）----
  {
    Cfg cfg = fas_cfg();
    cfg.set("FAS_TARGET_FPS=60");
    cfg.set("FAS_MARGIN_BASE=0");
    SceneLikeController c;
    c.configure(build_fas_params(cfg));
    c.set_policy_tops({{"policy0", 1400000}});   // 日用封顶 1400000（f4 里 index 2）
    c.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    check(c.states()[0].cap_index == 2,
          "cap_index 应落在日用封顶 1400000，实际 " + std::to_string(c.states()[0].cap_index));
    // 极限掉帧：控制量要最高频，但也只能到封顶
    for (int i = 0; i < 20; ++i) c.tick(none, 1000 + i * 1000, 20.0, 30.0);
    check(c.targets()[0].target_max <= 1400000,
          "FAS 目标不得越过日用封顶，实际 " + std::to_string(c.targets()[0].target_max));

    // 不给 tops 时才允许到硬件最高频
    SceneLikeController c2;
    c2.configure(build_fas_params(cfg));
    c2.init_policies({mk("policy0", {0, 1, 2, 3}, f4())});
    check(c2.states()[0].cap_index == 0, "没有日用封顶时 cap_index=0（硬件最高）");
    for (int i = 0; i < 20; ++i) c2.tick(none, 1000 + i * 1000, 20.0, 30.0);
    check(c2.targets()[0].target_max == 1800000,
          "无封顶时应急速升到硬件最高，实际 " + std::to_string(c2.targets()[0].target_max));
  }

  if (g_fail == 0) std::printf("fas_law_tests: OK\n");
  else std::printf("fas_law_tests: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
