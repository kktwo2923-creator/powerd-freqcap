// 频率接管（LIMIT_MODE=scene）决策器测试
// 覆盖：窗口两头都写 / 只压自己写过的 min / governor 门 / 步进 / dwell / 关键簇 min=max
#include <cstdio>
#include <string>

#include "takeover.hpp"

namespace {
int g_fail = 0;
void check(bool cond, const std::string& what) {
  if (!cond) { std::printf("FAIL: %s\n", what.c_str()); ++g_fail; }
}
powerd::TakeoverRequest base_req() {
  powerd::TakeoverRequest r;
  r.policy = "policy6";
  r.target_max = 2611200;   // 8E5 中间簇甜点上沿 71.97%
  r.hw_min = 384000;
  r.hw_max = 4608000;
  r.cur_min = 384000;
  r.cur_max = 4608000;
  r.now_ms = 1000;
  return r;
}
}  // namespace

int main() {
  using namespace powerd;

  // ---- 关闭时什么都不做 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = false;
    t.configure(p);
    const auto d = t.decide(base_req());
    check(!d.write_min && !d.write_max, "关闭时不应写任何节点");
    check(std::string(d.reason) == "disabled", "关闭原因 disabled");
  }

  // ---- 开启：上限下降 + 下限按 profile 抬起（窗口两头都动）----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_step_pct = 4;
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 1747200;   // 8E5 XL 下限 39.7%
    const auto d = t.decide(r);
    check(d.write_max && d.max == 2611200, "上限应写到甜点上沿");
    check(d.write_min && d.min == 1747200, "下限应抬到 profile 地板");
    check(std::string(d.reason) == "min+max", "首次应 min+max");
  }

  // ---- 目标没变：两个都不写 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 1747200;
    r.cur_max = 2611200;
    r.cur_min = 1747200;
    const auto d = t.decide(r);
    check(!d.write_min && !d.write_max, "目标一致时应 hold");
    check(std::string(d.reason) == "hold", "原因 hold");
  }

  // ---- 厂商 boost：cur_min 高于我们想要的值且不是我们写的 → 不压 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 1747200;
    r.cur_min = 3000000;   // perfd 抬起来的 boost，我们没写过
    r.cur_max = 2611200;
    const auto d = t.decide(r);
    check(!d.write_min, "厂商 min 不应被压下去");
    check(std::string(d.reason) == "vendor-min", "原因 vendor-min");
    check(t.own_min("policy6") == 0, "没写过就记为 0");
  }

  // ---- 自己写过的 min 可以往下收（切场景降负载）----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_step_pct = 4;
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 2000000;
    auto d = t.decide(r);
    check(d.write_min && d.min == 2000000, "先抬到 2.0G");
    r.cur_min = 2000000;     // 节点现在是我们的值
    r.cur_max = 2611200;     // 上限不变，只看 min 行为
    r.floor_min = 1200000;   // 负载降了，地板也降
    r.now_ms = 5000;
    d = t.decide(r);
    check(d.write_min && d.min == 1200000, "自己写过的 min 可以往下压");
    check(std::string(d.reason) == "min", "只写 min");
  }

  // ---- 步进：变化小于 hw_max*step 不写 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_step_pct = 10;   // 460.8MHz 以内不写
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 1747200;
    auto d = t.decide(r);
    check(d.write_min, "首次写入不受步进限制");
    r.cur_min = 1747200;
    r.cur_max = 2611200;     // 上限不变
    r.floor_min = 1947200;   // +200MHz < 460.8MHz
    r.now_ms = 9000;
    d = t.decide(r);
    check(!d.write_min, "步进内不写");
    check(std::string(d.reason) == "step", "原因 step");
  }

  // ---- dwell：间隔不足不写 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_step_pct = 0;
    p.min_dwell_ms = 3000;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 1747200;
    auto d = t.decide(r);
    check(d.write_min, "首次写入不受 dwell 限制");
    r.cur_min = 1747200;
    r.cur_max = 2611200;   // 上限不变
    r.floor_min = 2200000;
    r.now_ms = 2500;   // 距上次 1.5s
    d = t.decide(r);
    check(!d.write_min, "dwell 内不写");
    check(std::string(d.reason) == "dwell", "原因 dwell");
    r.now_ms = 4800;   // 距上次 3.8s
    d = t.decide(r);
    check(d.write_min && d.min == 2200000, "dwell 之后可以写");
  }

  // ---- powersave：min 一个字都不写，但 max 照压 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    t.configure(p);
    auto r = base_req();
    r.floor_min = 1747200;
    r.cur_max = 4608000;
    r.gov_unsafe = true;
    const auto d = t.decide(r);
    check(!d.write_min, "powersave 下不写 min");
    check(d.write_max, "powersave 下 max 仍要限");
    check(std::string(d.reason) == "max-only(gov)", "原因 max-only(gov)");
  }

  // ---- 关键簇：min = max = 目标 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    t.configure(p);
    auto r = base_req();
    r.critical = true;
    r.cur_max = 4608000;
    r.cur_min = 384000;
    const auto d = t.decide(r);
    check(d.write_min && d.write_max, "关键簇两头都写");
    check(d.min == 2611200 && d.max == 2611200, "关键簇 min=max=目标");
    check(std::string(d.reason) == "critical-lock", "原因 critical-lock");
  }

  // ---- 窗口夹紧：floor 超过上限时 min 不能大于 max（内核会 EINVAL）----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.target_max = 1200000;
    r.floor_min = 1747200;   // profile 地板比本轮上限还高
    const auto d = t.decide(r);
    check(d.min == 1200000, "min 必须夹到 max");
    check(d.write_max && d.max == 1200000, "上限照写");
  }

  // ---- 全局下限百分比：TAKEOVER_MIN_PCT ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_pct = 40;   // 4.608G 的 40% = 1.8432G，吸附由上层做，这里只算比例
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 0;
    const auto d = t.decide(r);
    check(d.min == 1843200, "全局下限按 hw_max*pct 计算");
  }

  // ---- min_floor_only：连自己的 min 也只抬不压 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    p.min_step_pct = 0;
    p.min_dwell_ms = 0;
    p.min_floor_only = true;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 2000000;
    auto d = t.decide(r);
    check(d.write_min, "先抬");
    r.cur_min = 2000000;
    r.cur_max = 2611200;   // 上限不变，只看 min
    r.floor_min = 1200000;
    r.now_ms = 6000;
    d = t.decide(r);
    check(!d.write_min, "floor-only 下不往下压");
    check(std::string(d.reason) == "floor-only", "原因 floor-only");
  }

  // ---- 无目标 / 未吸附的 0 值不写 ----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;   // 本组用例验证下限逻辑（默认是 max-only）
    t.configure(p);
    auto r = base_req();
    r.target_max = 0;
    const auto d = t.decide(r);
    check(!d.write_min && !d.write_max, "无目标不写");
    check(std::string(d.reason) == "no-target", "原因 no-target");
  }

  // ---- 默认 max-only：不写任何 min（用户最终确认的语义）----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;          // write_min 留默认 false
    p.min_dwell_ms = 0;
    t.configure(p);
    auto r = base_req();
    r.floor_min = 1747200;
    r.cur_max = 4608000;
    const auto d = t.decide(r);
    check(d.write_max && d.max == 2611200, "max-only：上限照压");
    check(!d.write_min, "max-only：一个字都不写 min");
    check(d.min == 0, "max-only：min 输出 0");
    check(std::string(d.reason) == "max-only", "max-only：原因 max-only");
    check(t.own_min("policy6") == 0, "max-only：不记 own_min");
    // 再次调用（上限已到位）应 hold
    r.cur_max = 2611200;
    const auto d2 = t.decide(r);
    check(!d2.write_max && !d2.write_min, "max-only：上限到位后 hold");
  }

  // ---- critical + gov_unsafe：也要记 max_writes（P2-5）----
  {
    FreqTakeover t;
    TakeoverParams p;
    p.enabled = true;
    p.write_min = true;
    t.configure(p);
    auto r = base_req();
    r.critical = true;
    r.gov_unsafe = true;
    r.cur_max = 4608000;
    r.target_max = 2611200;
    const long before = t.max_writes();
    const auto d = t.decide(r);
    check(d.write_max && !d.write_min, "critical+gov_unsafe 只写 max");
    check(t.max_writes() == before + 1, "critical+gov_unsafe 应 ++max_writes_");
  }

  // ---- 窗口上移时先写 max（P2-6）----
  {
    TakeoverDecision d;
    d.write_max = true;
    d.write_min = true;
    d.max = 3000000;
    d.min = 2000000;
    TakeoverRequest r;
    r.cur_max = 1500000;
    check(takeover_write_max_first(d, r), "max 高于 cur_max 应先写 max");
    r.cur_max = 2500000;
    d.max = 2500000;
    d.min = 2600000;
    check(takeover_write_max_first(d, r), "min 将高于 cur_max 应先写 max");
    r.cur_max = 3000000;
    d.max = 2500000;
    d.min = 1000000;
    check(!takeover_write_max_first(d, r), "窗口下移应先写 min");
    d.write_max = false;
    check(!takeover_write_max_first(d, r), "不写 max 时不必先写 max");
  }

  if (g_fail == 0) std::printf("test_takeover: ALL PASS\n");
  return g_fail == 0 ? 0 : 1;
}
