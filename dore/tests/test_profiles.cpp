// SoC profile / 簇角色百分比档回归测试。
//
// 守的坑：
//   1. 只有"按 policy 名的绝对频率"，换机型就完全失配（这是 dore 曾经只能跑 SM8850 的原因）；
//   2. 百分比档按簇排名应用，"最狠的簇"和"最弱的簇"不能搞反；
//   3. 没有匹配到任何 SoC 时要能回退到 default.toml，而不是"整个 profile 不生效"；
//   4. 生成器不能覆盖手写 profile（曾把 SM8850 的实测参数冲掉）。
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "soc_profile.hpp"

using namespace powerd;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

// profile 目录：优先环境变量，其次设备路径，最后按源码树相对路径找。
// 原实现硬编码 /sdcard/3/限频/dore/profiles —— 在 CI / 沙箱 / 其它机型上
// 整个测试全红，profile 逻辑等于没有回归保护。
std::string g_dir;
const std::string& profile_dir() {
  if (!g_dir.empty()) return g_dir;
  if (const char* env = std::getenv("POWERD_PROFILE_DIR"); env && *env) {
    g_dir = env;
    return g_dir;
  }
  const char* cands[] = {
      "/sdcard/3/限频/dore/profiles",
      "/storage/emulated/0/3/限频/dore/profiles",
      "../profiles",
      "profiles",
  };
  for (const char* c : cands) {
    struct stat st {};
    if (::stat((std::string(c) + "/SM8850.toml").c_str(), &st) == 0) {
      g_dir = c;
      return g_dir;
    }
  }
  g_dir = "profiles";
  return g_dir;
}

}  // namespace

int main() {
  // ---- 1) 手写 profile：绝对 soft_limit + 簇角色档并存 ----
  {
    const auto prof = load_profile_file(profile_dir() + "/SM8850.toml");
    check(prof.loaded, "SM8850.toml 应能加载");
    check(prof.soc == "SM8850", "soc 名应为 SM8850，实际 " + prof.soc);
    bool has_alias = false;
    for (const auto& a : prof.aliases) if (a == "canoe") has_alias = true;
    check(has_alias, "aliases 应包含 canoe");
    const auto* p0 = prof.policy("policy0");
    check(p0 != nullptr && p0->soft_limit == 2899200,
          "手写 profile 的绝对 soft_limit 不能被生成器冲掉");
    // walt 默认档：专属键必须真的被解析出来，否则 profile 里写了也只是注释
    check(p0 != nullptr && p0->hispeed_load == 90 && p0->hispeed_freq == 2112000 &&
              p0->hispeed_cond_freq == 1228800 && p0->up_rate_limit_us == 1000 &&
              p0->down_rate_limit_us == 8000 && p0->pl == 0 &&
              p0->rtg_boost_freq == 1113600 && p0->boost == "0",
          "policy0 的 walt 参数（hispeed_load/freq/cond/rate/pl/rtg/boost）应全部解析");
    const auto* p6 = prof.policy("policy6");
    check(p6 != nullptr && p6->hispeed_load == 85 && p6->hispeed_freq == 1977600 &&
              p6->hispeed_cond_freq == 1747200 && p6->down_rate_limit_us == 6000 &&
              p6->rtg_boost_freq == 1267200,
          "policy6 的 walt 参数应全部解析");
    // 没写 walt 键的 profile 必须保持"不写"（-1/空），不能退化成写 0 ——
    // hispeed_freq 写 0 等于把跃迁开关关掉，这是最隐蔽的一类回归
    const auto gen = load_profile_file(profile_dir() + "/SM8650.toml");
    const auto* g0 = gen.policy("policy0");
    check(g0 == nullptr || (g0->hispeed_load < 0 && g0->hispeed_cond_freq < 0 &&
                            g0->pl < 0 && g0->rtg_boost_freq < 0 && g0->boost.empty()),
          "未写 walt 键的 profile 应保持不写（-1/空），不能默认写 0");
    // 两个簇：idx0=little, idx1=prime
    const auto* b0 = band_for(prof, 0, 2);
    const auto* b1 = band_for(prof, 1, 2);
    check(b1 != nullptr && b1->floor_pct == 40, "prime 簇应拿到 floor_pct=40");
    check(b0 == nullptr || b0->soft_limit_pct == 0, "little 簇不应被设上限百分比");
  }

  // ---- 2) 自动生成的 profile：别名 + 百分比档 ----
  {
    const auto prof = load_profile_file(profile_dir() + "/SM8650.toml");
    check(prof.loaded, "SM8650.toml（生成）应能加载");
    bool pine = false;
    for (const auto& a : prof.aliases) if (a == "pineapple") pine = true;
    check(pine, "SM8650 的 aliases 应包含 pineapple");
    const auto* mid = band_for(prof, 1, 4);
    check(mid != nullptr && mid->soft_limit_pct == 72,
          "4 簇机型：第 2 个簇应命中 [cluster.mid] 72%");
    const auto* prime = band_for(prof, 3, 4);
    check(prime != nullptr && prime->floor_pct == 40, "4 簇机型：最大簇应命中 prime 下限 40%");
  }

  // ---- 3) 按 SoC key 匹配（ro.board.platform + ro.soc.model 拼起来的串）----
  {
    const auto prof = load_profile_for_soc(profile_dir(), "canoe SM8850-AC sm8850");
    check(prof.loaded && prof.soc == "SM8850", "canoe SM8850-AC 应匹配到 SM8850，实际 " + prof.soc);
    const auto m = load_profile_for_soc(profile_dir(), "mt6989 MT6989");
    check(m.loaded && m.soc == "MT6989", "天玑 9300 应匹配到 MT6989，实际 " + m.soc);
  }

  // ---- 4) 未知 SoC：回退 default.toml ----
  {
    const auto prof = load_profile_for_soc(profile_dir(), "some_unknown_soc sm1234");
    check(prof.loaded, "未知 SoC 应回退 default.toml");
    check(prof.soc == "default", "回退后 soc 应为 default，实际 " + prof.soc);
    const auto* mid = band_for(prof, 1, 3);
    check(mid != nullptr && mid->soft_limit_pct == 72, "default 也应有 mid 72% 档");
  }

  // ---- 5) band_for 的兜底语义 ----
  {
    SocProfile p;
    p.loaded = true;
    p.band_mid.soft_limit_pct = 60;
    // 4 个簇：0=little、3=prime、1/2=中间
    check(band_for(p, 0, 4) == nullptr, "little 没有配置时不应命中 mid");
    check(band_for(p, 1, 4) != nullptr, "中间簇应命中 mid");
    check(band_for(p, 2, 4) != nullptr, "第二个中间簇也应命中 mid");
    check(band_for(p, 3, 4) == nullptr, "prime 没有配置时不应命中 mid");
    check(band_for(p, 0, 2) == nullptr, "两簇时 little 不应命中 mid");
    p.bands[0].soft_limit_pct = 50;
    check(band_for(p, 0, 4) != nullptr && band_for(p, 0, 4)->soft_limit_pct == 50,
          "显式 [cluster.0] 应命中");
  }

  if (g_fail == 0) std::printf("profiles_tests: OK\n");
  else std::printf("profiles_tests: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
