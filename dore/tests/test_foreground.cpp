// 前台/窗口栈侦测（P2）回归测试。
//
// 守的坑：
//   1. 输入法窗口抢焦点：聊天时输入法全屏可见，旧逻辑会把它当前台 -> 场景/游戏态全乱；
//   2. 小窗（freeform / PiP）被当成"在玩游戏"，FAS 对着 1/4 屏的窗口调频；
//   3. 横屏下小窗聊天的窗口面积够大就被误判成前台；
//   4. 被遮挡 / 不可见的窗口仍然参与打分（旧实现在 flush 时靠 visible 兜，容易漏）；
//   5. 系统窗口（systemui / android）参与竞争。
// 这些都靠纯函数 select_foreground() 覆盖，不需要真机。
#include <cstdio>
#include <string>
#include <vector>

#include "foreground_watcher.hpp"

using namespace powerd;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

// 造一段 dumpsys window 文本（贴近 Android 12+ 的真实格式）
std::string win_block(const std::string& pkg, int l, int t, int r, int b, bool visible,
                      bool obscured, bool focused, const std::string& extra = "") {
  std::string s;
  s += "  Window #0 Window{8b1b77a u0 " + pkg + "/" + pkg + ".Main}:\n";
  s += "    mAttrs={(0,0)(fillxfill) ty=APPLICATION fmt=TRANSLUCENT\n";
  s += extra;
  s += "    mFrame=[" + std::to_string(l) + "," + std::to_string(t) + "][" +
       std::to_string(r) + "," + std::to_string(b) + "]\n";
  s += "    Frames: containing=[0,0][1080,2400] display=[" + std::to_string(l) + "," +
       std::to_string(t) + "][" + std::to_string(r) + "," + std::to_string(b) + "]\n";
  s += std::string("    mObscured=") + (obscured ? "true" : "false") + "\n";
  s += visible ? "    mViewVisibility=0x0 mHaveFrame=true\n" : "    mViewVisibility=0x8\n";
  if (focused) s += "    mObtainsFocus=true\n";
  return s;
}

const std::set<std::string> kIgnore = {"android", "com.android.systemui"};
const std::set<std::string> kIme = default_ime_packages();

ForegroundResult pick(const std::string& dump, int w = 1080, int h = 2400) {
  return select_foreground(parse_windows_dump(dump), w, h, kIgnore, kIme);
}

}  // namespace

int main() {
  // ---- 1) 全屏游戏（竖屏）----
  {
    const std::string dump =
        "  Window #0 Window{aaa u0 com.tencent.tmgp.sgame/com.tencent.tmgp.sgame.SGame}:\n" +
        win_block("com.tencent.tmgp.sgame", 0, 0, 1080, 2400, true, false, true) +
        "  mCurrentFocus=Window{aaa u0 com.tencent.tmgp.sgame/com.tencent.tmgp.sgame.SGame}\n" +
        "  mFocusedApp=ActivityRecord{bbb u0 com.tencent.tmgp.sgame/.SGame t12}\n";
    const auto r = pick(dump);
    check(r.package == "com.tencent.tmgp.sgame", "全屏游戏应被识别，实际 " + r.package);
    check(!r.freeform_visible, "全屏游戏不应标记小窗");
    check(!r.ime_visible, "没有输入法窗口");
    check(!r.landscape, "1080x2400 应为竖屏");
  }

  // ---- 2) 输入法全屏抢焦点：前台仍是游戏 ----
  {
    std::string dump;
    dump += win_block("com.tencent.tmgp.sgame", 0, 0, 1080, 2400, true, false, false);
    dump += "  Window #1 Window{ccc u0 com.sohu.inputmethod.sogou/com.sohu.inputmethod.sogou.SogouIME}:\n";
    dump += "    mAttrs={(0,1500)(fillx900) ty=INPUT_METHOD fmt=TRANSLUCENT\n";
    dump += "    Frames: display=[0,1500][1080,2400]\n";
    dump += "    mViewVisibility=0x0\n";
    dump += "    mObscured=false\n";
    dump += "  mCurrentFocus=Window{ccc u0 com.sohu.inputmethod.sogou/com.sohu.inputmethod.sogou.SogouIME}\n";
    const auto r = pick(dump);
    check(r.ime_visible, "应检测到输入法窗口");
    check(r.package == "com.tencent.tmgp.sgame",
          "输入法抢焦点时前台仍应是游戏，实际 " + r.package);
  }

  // ---- 3) 小窗（PiP/freeform）可见：前台是游戏，但标记小窗 ----
  {
    std::string dump = win_block("com.tencent.tmgp.sgame", 0, 0, 1080, 2400, true, false, true);
    dump += "  Window #1 Window{ddd u0 com.tencent.mm/com.tencent.mm.ui.LauncherUI}:\n";
    dump += "    mAttrs={(0,0)(fillxfill) ty=APPLICATION\n";
    dump += "    mWindowMode=freeform\n";
    dump += "    Frames: display=[700,1500][1060,2300]\n";
    dump += "    mViewVisibility=0x0\n";
    dump += "    mObscured=false\n";
    const auto r = pick(dump);
    check(r.freeform_visible, "应标记有小窗（freeform）");
    check(r.package == "com.tencent.tmgp.sgame", "小窗不应当选前台，实际 " + r.package);
  }

  // ---- 4) 只有小窗（游戏挂在后台）：没有前台候选 ----
  {
    std::string dump = "  Window #0 Window{eee u0 com.android.chrome/com.android.chrome.Main}:\n";
    dump += "    mAttrs={(0,0)(fillxfill) ty=APPLICATION\n";
    dump += "    Frames: display=[700,1500][1060,2300]\n";   // 约 12% 面积
    dump += "    mViewVisibility=0x0\n";
    dump += "    mObscured=false\n";
    const auto r = pick(dump);
    check(r.freeform_visible, "小窗应被标记");
    check(r.package.empty(), "没有全屏候选时前台应为空，实际 " + r.package);
  }

  // ---- 5) systemui（下拉通知/状态栏）抢焦点：前台仍是应用 ----
  {
    std::string dump = win_block("com.tencent.tmgp.sgame", 0, 0, 1080, 2400, true, false, false);
    dump += "  Window #1 Window{fff u0 com.android.systemui/com.android.systemui.Expand}:\n";
    dump += "    mAttrs={(0,0)(fillxfill) ty=SYSTEM\n";
    dump += "    Frames: display=[0,0][1080,2400]\n";
    dump += "    mViewVisibility=0x0\n";
    dump += "    mObscured=false\n";
    dump += "  mCurrentFocus=Window{fff u0 com.android.systemui/com.android.systemui.Expand}\n";
    const auto r = pick(dump);
    check(r.package == "com.tencent.tmgp.sgame", "systemui 不应当前台，实际 " + r.package);
  }

  // ---- 6) 横屏：只认面积过半的窗口 ----
  {
    // 横屏 2400x1080；焦点在 40% 面积的小窗上，全屏游戏应该胜出
    std::string dump = win_block("com.tencent.tmgp.sgame", 0, 0, 2400, 1080, true, false, false);
    dump += "  Window #1 Window{ggg u0 com.tencent.mm/com.tencent.mm.ui.LauncherUI}:\n";
    dump += "    mAttrs={(0,0)(fillxfill) ty=APPLICATION\n";
    dump += "    Frames: display=[1400,300][2400,1000]\n";   // ~36%
    dump += "    mViewVisibility=0x0\n";
    dump += "    mObscured=false\n";
    dump += "    mObtainsFocus=true\n";
    dump += "  mCurrentFocus=Window{ggg u0 com.tencent.mm/com.tencent.mm.ui.LauncherUI}\n";
    const auto r = select_foreground(parse_windows_dump(dump), 2400, 1080, kIgnore, kIme);
    check(r.landscape, "应识别为横屏");
    check(r.package == "com.tencent.tmgp.sgame",
          "横屏焦点在小窗上时应选全屏游戏，实际 " + r.package);
  }

  // ---- 7) 被遮挡的窗口不参与 ----
  {
    std::string dump = win_block("com.tencent.tmgp.sgame", 0, 0, 1080, 2400, true, true, true);
    dump += win_block("com.android.settings", 0, 0, 1080, 2400, true, false, false);
    const auto r = pick(dump);
    check(r.package == "com.android.settings",
          "被遮挡的窗口不应参与竞争，实际 " + r.package);
  }

  // ---- 8) 完全不可见的窗口不参与 ----
  {
    std::string dump = win_block("com.tencent.tmgp.sgame", 0, 0, 1080, 2400, false, false, true);
    const auto r = pick(dump);
    check(r.package.empty(), "不可见窗口不应有前台，实际 " + r.package);
  }

  // ---- 8b) 只打 mSurfaceShown 的 ROM 也要认出前台 ----
  {
    std::string dump = "  Window #0 Window{hhh u0 com.tencent.tmgp.sgame/com.tencent.tmgp.sgame.SGame}:\n";
    dump += "    mAttrs={(0,0)(fillxfill) ty=APPLICATION\n";
    dump += "    Frames: display=[0,0][1080,2400]\n";
    dump += "    mHasSurface=true isReadyForDisplay()=true mSurfaceShown=true\n";
    dump += "    mObscured=false\n";
    dump += "    mObtainsFocus=true\n";
    const auto r = pick(dump);
    check(r.package == "com.tencent.tmgp.sgame",
          "只有 mSurfaceShown 的 ROM 也应识别前台，实际 " + r.package);
  }

  // ---- 9) 包名解析与名单 ----
  {
    check(parse_pkg_token(
              "  mCurrentFocus=Window{8b1b77a u0 com.android.settings/com.android.settings.Main}") ==
              "com.android.settings",
          "parse_pkg_token 应抠出包名");
    check(parse_pkg_token("  mFocusedApp=ActivityRecord{bbb u0 com.tencent.tmgp.sgame/.SGame t12}") ==
              "com.tencent.tmgp.sgame",
          "mFocusedApp 格式也要能解析");
    check(parse_pkg_token("no package here") == "", "没有包名时返回空");

    const auto pk = parse_pkg_set("com.a.b, com.c.d  com.e.f");
    check(pk.size() == 3, "parse_pkg_set 支持空格与逗号，实际 " + std::to_string(pk.size()));
    check(default_ime_packages().count("com.sohu.inputmethod.sogou") == 1, "内置输入法名单含搜狗");

    // FG_IGNORE_PKGS 里配置的包不参与
    std::string dump = win_block("com.example.floatwin", 0, 0, 1080, 2400, true, false, true);
    auto ignore = kIgnore;
    ignore.insert("com.example.floatwin");
    const auto r = select_foreground(parse_windows_dump(dump), 1080, 2400, ignore, kIme);
    check(r.package.empty(), "忽略名单里的包不应当前台，实际 " + r.package);
  }

  // ---- 10) 全屏游戏 + 微信小窗：游戏不在 only-freeform ----
  {
    std::string dump = win_block("com.tencent.tmgp.sgame", 0, 0, 1080, 2400, true, false, true);
    dump += "  Window #1 Window{ddd u0 com.tencent.mm/com.tencent.mm.ui.LauncherUI}:\n";
    dump += "    mAttrs={(0,0)(fillxfill) ty=APPLICATION\n";
    dump += "    mWindowMode=freeform\n";
    dump += "    Frames: display=[700,1500][1060,2300]\n";
    dump += "    mViewVisibility=0x0\n";
    dump += "    mObscured=false\n";
    const auto r = pick(dump);
    check(r.package == "com.tencent.tmgp.sgame", "全屏游戏仍应当前台，实际 " + r.package);
    check(r.freeform_visible, "应标记有小窗");
    check(r.fullscreen_pkgs.count("com.tencent.tmgp.sgame") == 1, "游戏应在 fullscreen_pkgs");
    check(r.freeform_pkgs.count("com.tencent.mm") == 1, "微信应在 freeform_pkgs");
    check(!r.is_pkg_only_freeform("com.tencent.tmgp.sgame"), "全屏游戏不是 only-freeform");
    check(r.is_pkg_only_freeform("com.tencent.mm"), "微信小窗是 only-freeform");
    check(r.is_pkg_only_freeform("com.tencent.mm:push"), "only-freeform 应剥离 :process");
  }

  // ---- 11) 游戏本身只在小窗 ----
  {
    std::string dump = "  Window #0 Window{eee u0 com.tencent.tmgp.sgame/com.tencent.tmgp.sgame.SGame}:\n";
    dump += "    mAttrs={(0,0)(fillxfill) ty=APPLICATION\n";
    dump += "    mWindowMode=freeform\n";
    dump += "    Frames: display=[700,1500][1060,2300]\n";
    dump += "    mViewVisibility=0x0\n";
    dump += "    mObscured=false\n";
    const auto r = pick(dump);
    check(r.freeform_visible, "游戏小窗应被标记");
    check(r.package.empty(), "只有游戏小窗时前台应为空，实际 " + r.package);
    check(r.is_pkg_only_freeform("com.tencent.tmgp.sgame"), "游戏仅小窗时 is_pkg_only_freeform");
    check(!r.is_pkg_only_freeform("com.tencent.mm"), "未出现的包不是 only-freeform");
  }

  if (g_fail == 0) std::printf("foreground_tests: OK\n");
  else std::printf("foreground_tests: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
