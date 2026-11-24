// 开关与控制器行为回归测试。
//
// 这里守的是历史上真实踩过的坑：
//   1. SceneLikeController 档位钳制顺序写反（先 floor 后 cap，而 cap_index 恒为 0），
//      结果 current_index 永远被钉在 0 档 —— FAS 帧感知限频整条链路不生效。
//   2. 旧版本全篇用 assert()：Release（-DNDEBUG）下整份测试空跑；而且
//      `a0.targets()[0]` 在 AUX 关闭（targets 为空）时下标越界，Debug 下直接段错误。
// 现改为 check() 计数 + 空返回值保护，并补上"控制器必须真的会动档位"的断言。
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "aux_controller.hpp"
#include "config.hpp"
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

struct Cfg final : ConfigLike {
  ConfigLoader c;
  Cfg() { c.load_defaults(); }
  bool has(const std::string& k) const override { return c.has(k); }
  long get_long(const std::string& k, long d) const override { return c.get_long(k, d); }
  double get_double(const std::string& k, double d) const override { return c.get_double(k, d); }
  bool get_bool(const std::string& k, bool d) const override { return c.get_bool(k, d); }
};

// 写一份 /proc/stat 片段：busy = user + sys，idle 单独给
void snapshot(const char* path, long user, long sys, long idle) {
  std::ofstream f(path);
  f << "cpu0 " << user << " 0 " << sys << " " << idle << " 0 0 0 0\n";
}

// 6 档 policy：hw = 2000000，AUX_FLOOR=30% -> floor_index = 5（600000）
CpuPolicy mk_policy() {
  CpuPolicy p;
  p.name = "policy0";
  p.cpus = {0};
  p.freqs = {2000000, 1800000, 1600000, 1400000, 1200000, 600000};
  p.hardware_max = 2000000;
  p.hardware_min = 600000;
  p.current_max = 2000000;
  p.valid = true;
  return p;
}

}  // namespace

int main() {
  const char* path = "/tmp/powerd-switch-stat";
  const CpuPolicy p = mk_policy();

  // ---- 1) AUX_ENABLED=0：不动档位，targets() 为空 ----
  {
    AuxParams off;
    off.enabled = false;
    off.min_dwell_ms = 0;
    AuxController a; a.configure(off); a.init_policies({p});
    CpuUtilSampler s;
    snapshot(path, 0, 0, 100); s.sample(path);
    snapshot(path, 20, 0, 380); s.sample(path);
    a.tick(s, 60000);
    check(a.states()[0].current_index == 0, "AUX 关闭时不改档位");
    check(a.targets().empty(), "AUX 关闭时 targets 必须为空（旧测试直接下标访问会段错误）");
  }

  // ---- 2) AUX_ENABLED=1：空闲能降档，且不越过 floor_index ----
  {
    AuxParams on;
    on.scene_mode = false;   // 步进路径
    on.enabled = true;
    on.up = 70; on.down = 40; on.hyst = 0;
    on.floor_pct = 30;
    on.step_up = 1; on.step_down = 1;
    on.min_dwell_ms = 0;
    on.prime_bias = 0;
    AuxController a; a.configure(on); a.init_policies({p});
    check(a.states()[0].floor_index == 5, "floor_index 应为 5（30% of 2000000）");
    CpuUtilSampler s;
    snapshot(path, 0, 0, 100); s.sample(path);
    snapshot(path, 20, 0, 380); s.sample(path);   // ~6% 负载
    a.tick(s, 60000);
    check(a.states()[0].current_index == 1,
          "AUX 空闲时应从日常封顶降一档，实际 " +
              std::to_string(a.states()[0].current_index));
    auto tg = a.targets();
    check(!tg.empty() && tg[0].target_max == p.freqs[1], "AUX target 频率应与档位一致");
    // 每次都要让 /proc/stat 真的有增量，否则 policy_load() 返回 -1（无增量）而跳过
    for (int i = 0; i < 12; ++i) {
      snapshot(path, 20 + i * 2, 0, 380 + i * 200); s.sample(path);
      a.tick(s, 60000 + i * 1000);
    }
    const auto& st = a.states()[0];
    check(st.current_index == st.floor_index, "AUX 应停在 floor_index，实际 " +
                                                 std::to_string(st.current_index));
    check(st.current_index < static_cast<int>(p.freqs.size()), "AUX 档位不得越界");
  }

  // ---- 3) FAS 帧率模式：帧率富余必须能降档（回归：钳制顺序反了会永远停在 0 档） ----
  {
    SceneLikeParams fp;
    fp.source = ControlSource::kFas;
    fp.enabled = true;
    fp.target_fps = 120.0;
    fp.margin_fps = 1.0;
    fp.floor_pct = 30;
    fp.step_up = 1; fp.step_down = 1; fp.hyst = 0;
    fp.min_dwell_ms = 0;
    fp.temp_c = 0;
    fp.prime_bias = false;
    SceneLikeController fas; fas.configure(fp); fas.init_policies({p});
    fas.set_suspended(false);
    check(fas.states()[0].cap_index == 0, "FAS cap_index 初始为 0");
    check(fas.states()[0].current_index == 0, "FAS 从最高档起步");
    CpuUtilSampler s;
    snapshot(path, 0, 0, 100); s.sample(path);
    for (int i = 0; i < 12; ++i) {
      snapshot(path, 10 + i, 0, 190 + i * 10); s.sample(path);
      fas.tick(s, 60000 + i * 1000, 200.0, 30.0);   // 目标 120，实测 200 -> 帧率富余
    }
    const auto& st = fas.states()[0];
    check(st.current_index > 0, "FAS 帧率富余时必须能降档（旧代码恒为 0 档）");
    check(st.current_index == st.floor_index, "FAS 应降到 floor_index 为止，实际 " +
                                                  std::to_string(st.current_index));
    auto tg = fas.targets();
    check(!tg.empty() && tg[0].target_max == p.freqs[st.floor_index],
          "FAS target 频率应与档位一致");
    // 掉帧：必须往回升（索引变小）
    for (int i = 0; i < 8; ++i) fas.tick(s, 70000 + i * 1000, 60.0, 30.0);
    check(fas.states()[0].current_index < st.floor_index, "FAS 掉帧时应升档，实际 " +
                                                              std::to_string(fas.states()[0].current_index));
  }

  // ---- 4) 温度保护：超阈值必须降档，即使负载很低 ----
  {
    SceneLikeParams tp;
    tp.source = ControlSource::kFas;
    tp.enabled = true;
    tp.target_fps = 0.0;
    tp.up = 99; tp.down = 0;
    tp.floor_pct = 30;
    tp.min_dwell_ms = 0;
    tp.temp_c = 45;
    SceneLikeController c; c.configure(tp); c.init_policies({p}); c.set_suspended(false);
    CpuUtilSampler s;
    snapshot(path, 0, 0, 100); s.sample(path);
    snapshot(path, 1, 0, 199); s.sample(path);
    c.tick(s, 60000, 0.0, 50.0);
    check(c.states()[0].forced_down, "超温应标记 forced_down");
    check(c.states()[0].current_index == 1, "超温应降一档，实际 " +
                                               std::to_string(c.states()[0].current_index));
  }

  // ---- 5) 配置解析：AUX_PRIME_BIAS 是整数，不能按布尔读 ----
  {
    Cfg cfg;
    check(build_aux_params(cfg).prime_bias, "出厂 AUX_PRIME_BIAS=5 应解析为启用");
    cfg.c.apply_override("AUX_PRIME_BIAS=0");
    check(!build_aux_params(cfg).prime_bias, "AUX_PRIME_BIAS=0 应解析为关闭");
    cfg.c.apply_override("AUX_PRIME_BIAS=15");
    check(build_aux_params(cfg).prime_bias, "AUX_PRIME_BIAS=15 应解析为启用");

    check(!build_fas_params(cfg).enabled, "FAS_CONTROL_ENABLED 默认关闭（由 APP 开关控制）");
    cfg.c.apply_override("FAS_CONTROL_ENABLED=0");
    check(!build_fas_params(cfg).enabled, "FAS_CONTROL_ENABLED=0 应关闭");
    cfg.c.apply_override("FAS_CONTROL_ENABLED=1");
    check(build_fas_params(cfg).enabled, "FAS_CONTROL_ENABLED=1 应启用");
  }

  // ---- 6) 白名单：GOV_P_* 前缀放行 + 新增键可被覆盖 ----
  {
    Cfg cfg;
    check(cfg.c.apply_override("GOV_P_policy0_UP_THRESHOLD=90"),
          "GOV_P_<小写 policy>_* 必须能写入（旧白名单只认大写 POLICY0）");
    check(cfg.c.get_long("GOV_P_policy0_UP_THRESHOLD") == 90, "GOV_P_ 覆盖值应生效");
    check(cfg.c.apply_override("ORIG_LEDGER=/tmp/x.originals"), "ORIG_LEDGER 应可配置");
    check(cfg.c.apply_override("SCENE_NAVIGATION_PKGS=com.map.app"), "SCENE_NAVIGATION_PKGS 应可配置");
    check(!cfg.c.apply_override("NOT_A_KEY=1"), "未知键仍必须被拒绝");
  }

  // ---- 7) 规划语义：game_fas 用 game cap，game_system 回硬件上限 ----
  {
    auto gf = make_policy_plan("policy0", 2000000, 0, 1500000, GameState::kGameFas);
    check(gf.mode == PolicyMode::kGameFas && gf.final_max == 1500000, "game_fas 用 game cap");
    auto gs = make_policy_plan("policy0", 2000000, 0, 1500000, GameState::kGameSystem);
    check(gs.mode == PolicyMode::kGameSystem && gs.final_max == 2000000, "game_system 回硬件上限");
    AuxController a; AuxParams ap; ap.enabled = true; ap.scene_mode = false;   // 测步进路径
    a.configure(ap);
    a.set_suspended(true);
    check(a.suspended(), "AUX 可暂停（进游戏时用）");
  }

  if (g_fail == 0) {
    std::printf("switch_tests: OK\n");
    return 0;
  }
  std::printf("switch_tests: %d FAILED\n", g_fail);
  return 1;
}
