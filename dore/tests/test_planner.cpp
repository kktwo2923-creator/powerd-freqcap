// 阶段三：统一频率规划（UnifiedPlanner / make_policy_plan）测试
#include <cstdio>
#include <string>
#include <vector>

#include "game_state.hpp"
#include "planner.hpp"

namespace {
int g_fail = 0;
void check(bool cond, const std::string& what) {
  if (!cond) { std::printf("FAIL: %s\n", what.c_str()); ++g_fail; }
}
}  // namespace

int main() {
  using namespace powerd;

  // ---- normal：daily+aux 生效 ----
  {
    PolicyPlan p = make_policy_plan("policy0", 2000000, 1200000, 1600000, GameState::kNormal);
    check(p.final_max == 1200000, "normal 应使用 aux cap");
    check(p.has_write, "normal 应有写入目标");
    check(p.mode == PolicyMode::kNormal, "normal 模式");
  }

  // ---- game_fas：使用 game cap ----
  {
    PolicyPlan p = make_policy_plan("policy3", 2400000, 1000000, 1800000, GameState::kGameFas);
    check(p.final_max == 1800000, "game_fas 应使用 game cap");
    check(p.mode == PolicyMode::kGameFas, "game_fas 模式");
  }

  // ---- game_system：解除模块 cap，回到硬件上限 ----
  {
    PolicyPlan p = make_policy_plan("policy3", 2400000, 1000000, 1800000, GameState::kGameSystem);
    check(p.final_max == 2400000, "game_system 应解除 aux/game cap 回到硬件上限");
    check(p.mode == PolicyMode::kGameSystem, "game_system 模式");
  }

  // ---- game_enter / game_exit_grace：接管态 = 先解锁到硬件上限 ----
  // 1.2.3 语义：进游戏先把满频交给接管方（系统调度 / FAS），自己不再叠日常封顶。
  // 旧断言期望 daily+aux，与 build_plan 的实现冲突（ctest 一直红）。
  {
    PolicyPlan a = make_policy_plan("policy0", 2000000, 1500000, 1800000, GameState::kGameEnter);
    PolicyPlan b = make_policy_plan("policy0", 2000000, 1500000, 1800000, GameState::kGameExitGrace);
    check(a.final_max == 2000000, "game_enter 应解锁到硬件上限");
    check(b.final_max == 2000000, "game_exit_grace 应保持硬件上限");
    check(a.mode == PolicyMode::kGameSystem && b.mode == PolicyMode::kGameSystem, "接管态模式");
  }

  // ---- 地板只认 hardware_min：不能把低配封顶"保险"抬回去 ----
  {
    PolicyPlan low; low.policy = "policy0"; low.hardware_max = 2000000; low.hardware_min = 0;
    low.daily_cap = 100000;              // 5%
    std::vector<PolicyPlan> out;
    UnifiedPlanner().plan({low}, &out);
    check(out[0].final_max == 100000,
          "5% 日用封顶不得被抬高（旧版有 daily*20% 地板），实际 " +
              std::to_string(out[0].final_max));

    PolicyPlan floored = low; floored.hardware_min = 300000;
    std::vector<PolicyPlan> out2;
    UnifiedPlanner().plan({floored}, &out2);
    check(out2[0].final_max == 300000, "低于 hardware_min 时应抬到 hardware_min");
  }

  // ---- UnifiedPlanner：多来源收敛 ----
  {
    std::vector<PolicyPlan> in;
    PolicyPlan a; a.policy = "policy0"; a.hardware_max = 2000000; a.aux_cap = 1200000;
    PolicyPlan b; b.policy = "policy3"; b.hardware_max = 2400000; b.game_cap = 1800000;
    b.mode = PolicyMode::kGameFas;
    in.push_back(a); in.push_back(b);
    std::vector<PolicyPlan> out;
    bool changed = UnifiedPlanner().plan(in, &out);
    check(changed, "planner 应报告有变更");
    check(out.size() == 2, "输出 policy 数");
    check(out[0].final_max == 1200000, "planner normal 收敛结果");
    check(out[1].final_max == 1800000, "planner game_fas 收敛结果");
    check(out[0].has_write && out[1].has_write, "两者均需写入");
  }

  // ---- 非法输入：不产生写入 ----
  {
    PolicyPlan z; z.policy = "policyX"; z.hardware_max = 0; z.aux_cap = 0;
    std::vector<PolicyPlan> out;
    bool changed = UnifiedPlanner().plan({z}, &out);
    check(!changed, "无有效上限时不应报告变更");
    check(out.size() == 1 && !out[0].has_write, "无有效上限不应写入");
  }

  // ---- SysfsExecutor dry-run：只统计，不碰设备 ----
  {
    SysfsExecutor exec(true, "/nonexistent-cpufreq-root");
    bool ok = exec.write_max_freq("policy0", 1500000, 0);
    check(ok, "dry-run 写入应返回成功");
    check(exec.write_count() == 1, "dry-run 写计数");
    check(exec.error_count() == 0, "dry-run 无错误");
    // 相同值 → skip
    exec.write_max_freq("policy0", 1500000, 1500000);
    check(exec.skip_count() == 1, "相同值应跳过");
    // 非法值
    exec.write_max_freq("policy0", -1, 0);
    check(exec.error_count() == 1, "非法值应计错误");
  }

  // ---- 路径构造 ----
  {
    check(scaling_max_freq_path("policy0", "/sys/devices/system/cpu/cpufreq") ==
              "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq",
          "scaling_max_freq_path 拼接");
  }

  if (g_fail == 0) std::printf("planner_tests: OK\n");
  return g_fail == 0 ? 0 : 1;
}
