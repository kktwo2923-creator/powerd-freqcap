// Scene 层测试：分类 / 映射 / 驻留 / prime 簇 / 大核偏移 / TOP_SHAVE / snap_freq
#include <cstdio>
#include <string>
#include <vector>
#include "scene_limiter.hpp"
using namespace powerd;

static int g_fail = 0;
static void check(bool ok, const std::string& msg) {
  if (!ok) { std::printf("FAIL: %s\n", msg.c_str()); ++g_fail; }
}

static CpuPolicy mk(const std::string& name, std::vector<int> cpus, std::vector<long> freqs,
                    long hw_max, long hw_min = 300000) {
  CpuPolicy p; p.name = name; p.cpus = cpus; p.freqs = freqs;
  p.hardware_max = hw_max; p.hardware_min = hw_min; p.valid = true; return p;
}

int main() {
  // ---- 前台包分类 ----
  check(classify_scene("com.android.camera") == SceneKind::kCamera, "camera 分类");
  check(classify_scene("com.map.app") == SceneKind::kNavigation, "navigation 分类");
  check(classify_scene("com.reader.pro") == SceneKind::kReading, "reading 分类");
  check(classify_scene("com.social.chat") == SceneKind::kSocial, "social 分类");
  check(classify_scene("com.music.player") == SceneKind::kMusic, "music 分类");
  check(classify_scene("com.media.video") == SceneKind::kMedia, "media 分类");
  check(classify_scene("com.game.action") == SceneKind::kInteractive, "interactive 分类");
  check(classify_scene("com.android.settings") == SceneKind::kStatic, "static 兜底分类");
  check(classify_scene("") == SceneKind::kStatic, "空包名为 static");

  std::vector<long> freqs0 = {1800000, 1600000, 1400000, 1200000};
  std::vector<long> freqs3 = {2800000, 2600000, 2400000, 2200000};
  std::vector<CpuPolicy> pols = {
      mk("policy0", {0, 1, 2, 3}, freqs0, 1800000),
      mk("policy3", {4, 5, 6, 7}, freqs3, 2800000),
  };

  SceneLimiterParams sp;
  sp.enabled = true;
  sp.static_pct = 50; sp.camera_pct = 80; sp.navigation_pct = 65; sp.reading_pct = 45;
  sp.social_pct = 55; sp.music_pct = 40; sp.media_pct = 60; sp.interactive_pct = 75;
  sp.min_dwell_sec = 4; sp.big_offset = 0; sp.top_shave = 0;
  sp.top_shave_protect_prime = true;

  // ---- prime 簇识别：硬件最高频所在 policy ----
  SceneLimiter sl; sl.configure(sp); sl.init_policies(pols);
  check(sl.prime_index() == 1, "prime 簇应为硬件最高频的 policy3");

  // ---- SCENE_*_PCT 映射 + 驻留 ----
  // camera 需要驻留 4s
  sl.observe("com.android.camera", 0);
  check(sl.active_pct() == 50, "驻留未满时仍为 static 百分比");
  sl.observe("com.android.camera", 3999);
  check(sl.active_pct() == 50, "驻留未满不切换");
  sl.observe("com.android.camera", 4000);
  check(sl.active_pct() == 80, "驻留满后切换到 camera 百分比");

  // static 立即生效
  sl.observe("com.android.settings", 4001);
  check(sl.active_pct() == 50, "static 立即生效");

  // music 驻留
  sl.observe("com.music.player", 5000);
  check(sl.active_pct() == 50, "music 驻留中");
  sl.observe("com.music.player", 9000);
  check(sl.active_pct() == 40, "music 驻留满生效");

  // ---- 每 policy 硬上限 ----
  auto caps = sl.caps();
  check(caps.size() == 2, "caps 数量");
  check(caps[0].policy == "policy0" && caps[1].policy == "policy3", "caps policy 顺序");
  check(caps[0].cap == 1200000, "policy0 上限吸附到可用频点");
  check(caps[1].cap == 2200000, "policy3 上限吸附到最近可用频点");
  // snap_freq：吸附到可用频点
  check(caps[0].cap == 1200000, "policy0 上限吸附到 1200000，实际 " + std::to_string(caps[0].cap));

  // ---- SCENE_BIG_OFFSET：非 prime 簇额外下调，下限 20% ----
  SceneLimiterParams bp = sp; bp.music_pct = 50; bp.big_offset = 10; bp.min_dwell_sec = 0;
  SceneLimiter bl; bl.configure(bp); bl.init_policies(pols);
  bl.observe("com.music.player", 0);
  auto bc = bl.caps();
  check(bc[0].pct == 40, "非 prime 簇额外下调 10%，实际 " + std::to_string(bc[0].pct));
  check(bc[1].pct == 50, "prime 簇不额外下调");
  check(bc[0].cap == 1200000, "非 prime 簇上限 30% 吸附到 1200000");
  // 下限 20%：30% - 20 = 10 -> 归到 20
  SceneLimiterParams lp = sp; lp.music_pct = 30; lp.big_offset = 20; lp.min_dwell_sec = 0;
  SceneLimiter ll; ll.configure(lp); ll.init_policies(pols);
  ll.observe("com.music.player", 0);
  check(ll.caps()[0].pct == 20, "大核额外下调后下限 20%，实际 " + std::to_string(ll.caps()[0].pct));

  // ---- TOP_SHAVE：非 prime 簇顶档削频，prime 受保护 ----
  SceneLimiterParams tp = sp; tp.music_pct = 100; tp.top_shave = 15; tp.top_shave_protect_prime = true;
  tp.min_dwell_sec = 0;
  SceneLimiter tl; tl.configure(tp); tl.init_policies(pols);
  tl.observe("com.music.player", 0);
  auto tc = tl.caps();
  check(tc[0].pct == 85, "非 prime 簇顶档削频 15%，实际 " + std::to_string(tc[0].pct));
  check(tc[1].pct == 100, "TOP_SHAVE_PROTECT_PRIME 时 prime 簇不削");

  SceneLimiterParams tnp = tp; tnp.top_shave_protect_prime = false;
  SceneLimiter tnl; tnl.configure(tnp); tnl.init_policies(pols);
  tnl.observe("com.music.player", 0);
  check(tnl.caps()[1].pct == 85, "未保护 prime 时 prime 簇也削频");

  // ---- SCENE_STATIC_PCT：只在熄屏时生效（APP 里这一项叫「息屏上限」） ----
  {
    SceneLimiterParams st = sp; st.min_dwell_sec = 0; st.static_pct = 25;
    SceneLimiter s1; s1.configure(st); s1.init_policies(pols);
    s1.observe("com.android.settings", 0);          // 亮屏下的 static（桌面/未归类）
    auto c1 = s1.caps();
    check(!c1[0].active, "亮屏 static 不封顶（否则桌面/设置也被一起压死）");
    s1.set_screen_off(true);                        // 熄屏
    auto c2 = s1.caps();
    check(c2[0].active, "熄屏 static 应封顶");
    check(c2[0].pct == 25, "熄屏应使用 SCENE_STATIC_PCT，实际 " + std::to_string(c2[0].pct));
    s1.set_screen_off(false);
    check(!s1.caps()[0].active, "亮屏后恢复不封顶");
  }

  // ---- 吸附方向：向下取，不能因为"最近邻"高于配置百分比 ----
  {
    SceneLimiterParams q = sp; q.min_dwell_sec = 0; q.camera_pct = 85;
    SceneLimiter sq; sq.configure(q); sq.init_policies(pols);
    sq.observe("com.android.camera", 0);
    auto cq = sq.caps();
    check(cq[1].cap == 2200000,
          "85% of 2800000=2380000 必须向下吸附到 2200000（最近邻会取 2400000），实际 " +
              std::to_string(cq[1].cap));
  }

  // ---- 场景包名名单：名单优先于子串启发式 ----
  {
    ScenePackages packs;
    packs.media = parse_pkg_list("com.ss.android.ugc.aweme tv.danmaku.bili");
    packs.music = parse_pkg_list("com.netease.cloudmusic,com.spotify.music");
    check(packs.media.size() == 2, "名单按空格解析出 2 项");
    check(packs.music.size() == 2, "名单兼容逗号分隔");

    SceneLimiterParams mp = sp; mp.min_dwell_sec = 0; mp.media_pct = 60; mp.music_pct = 40;
    SceneLimiter ml; ml.configure(mp); ml.set_packages(packs); ml.init_policies(pols);

    // 抖音包名里没有 video/media 子串，旧逻辑（子串）会误判成 static
    check(classify_scene("com.ss.android.ugc.aweme") == SceneKind::kStatic,
          "子串启发式确实识别不出抖音（对照组）");
    check(ml.classify("com.ss.android.ugc.aweme") == SceneKind::kMedia, "名单命中 -> media");
    check(ml.classify("tv.danmaku.bili") == SceneKind::kMedia, "名单命中 -> media（B站）");
    check(ml.classify("com.spotify.music") == SceneKind::kMusic, "名单命中 -> music");
    check(ml.classify("com.android.settings") == SceneKind::kStatic, "名单未命中 -> static");
    check(ml.classify("com.map.app") == SceneKind::kStatic,
          "名单非空时不再走子串启发式（map 也应判 static）");

    ml.observe("com.ss.android.ugc.aweme", 0);
    check(ml.scene() == SceneKind::kMedia, "observe 走名单判定");
    check(ml.active_pct() == 60, "media 用 SCENE_MEDIA_PCT，实际 " + std::to_string(ml.active_pct()));

    // 名单清空 -> 退回子串启发式，老配置不会全部失效
    ScenePackages empty;
    SceneLimiter el; el.configure(mp); el.set_packages(empty); el.init_policies(pols);
    check(el.packages().empty(), "空名单");
    check(el.classify("com.media.video") == SceneKind::kMedia, "空名单退回子串启发式");
  }

  if (g_fail == 0) std::printf("scene_tests: OK\n");
  else std::printf("scene_tests: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
