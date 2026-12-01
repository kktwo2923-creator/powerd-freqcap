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
#include <cstdlib>
#include <string>
#include <vector>
#include <filesystem>
#include <sys/stat.h>
#include <fcntl.h>
#include <ctime>
#include <fstream>
#include <set>
#include <unistd.h>

#include "foreground_watcher.hpp"
#include "foreground_cpuset.hpp"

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


  // ---- 12) 前台检测 v2：cpuset 快路径 + 进程存活（Kin v1.1b）----
  {
    namespace fs = std::filesystem;
    const fs::path root =
        fs::temp_directory_path() / ("powerd_fg_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "proc", ec);
    fs::create_directories(root / "cpuset", ec);
    CpusetPaths paths;
    paths.procs = (root / "cpuset" / "cgroup.procs").string();
    paths.tasks = (root / "cpuset" / "tasks").string();
    paths.proc_root = (root / "proc").string();

    auto add_proc = [&](int pid, const std::string& name) {
      const fs::path d = root / "proc" / std::to_string(pid);
      fs::create_directories(d, ec);
      std::ofstream f((d / "cmdline").string(), std::ios::binary | std::ios::trunc);
      f.write(name.data(), static_cast<std::streamsize>(name.size()));
      f.put('\0');
    };
    auto set_pids = [&](const std::vector<int>& pids, bool tasks) {
      std::ofstream f(tasks ? paths.tasks : paths.procs, std::ios::trunc);
      for (int p : pids) f << p << '\n';
    };
    const std::set<std::string> ignore = {"com.oplus.games"};

    // 12.1 空 cpuset
    {
      const auto r = scan_top_app(paths, ignore);
      check(r.best.empty() && !r.saw_black, "空 cpuset 不应给出前台");
    }
    // 12.2 单个应用
    add_proc(101, "com.tencent.tmgp.sgame");
    set_pids({101}, false);
    {
      const auto r = scan_top_app(paths, ignore);
      check(r.best == "com.tencent.tmgp.sgame",
            "cgroup.procs 单进程应选中，实际 " + r.best);
    }
    // 12.3 剥 :子进程后缀
    add_proc(102, "com.tencent.tmgp.sgame:unity");
    set_pids({102}, false);
    {
      const auto r = scan_top_app(paths, ignore);
      check(r.best == "com.tencent.tmgp.sgame", ":unity 应剥掉，实际 " + r.best);
    }
    // 12.4 桌面在 top-app + 游戏 → 跳过黑名单
    add_proc(103, "com.oppo.launcher");
    add_proc(104, "com.miHoYo.Yuanshen");
    set_pids({103, 104}, false);
    {
      const auto r = scan_top_app(paths, ignore);
      check(r.best == "com.miHoYo.Yuanshen", "桌面应被黑名单跳过，实际 " + r.best);
      check(r.saw_black, "应标记看到过黑名单");
    }
    // 12.5 只有桌面 → Kin 语义：返回包名，由调用方按黑名单处理
    set_pids({103}, false);
    {
      const auto r = scan_top_app(paths, ignore);
      check(r.best == "com.oppo.launcher" && r.saw_black,
            "Kin 语义下桌面照常返回，由上层黑名单过滤");
    }
    // 12.6 cgroup.procs 空时回退 tasks
    set_pids({}, false);
    set_pids({104}, true);
    {
      const auto r = scan_top_app(paths, ignore);
      check(r.best == "com.miHoYo.Yuanshen",
            "cgroup.procs 空时应回退 tasks，实际 " + r.best);
    }
    // 12.7 want_found（小窗/分屏判据）
    {
      const auto r = scan_top_app(paths, ignore, "com.miHoYo.Yuanshen");
      check(r.want_found, "want 在 top-app 时应报告 found");
      const auto r2 = scan_top_app(paths, ignore, "com.absent.app");
      check(!r2.want_found, "want 不在 top-app 时不应误报");
    }
    // 12.8 package_running
    {
      check(package_running("com.miHoYo.Yuanshen", paths.proc_root), "存活进程应命中");
      check(!package_running("com.absent.app", paths.proc_root), "不存在的包不应命中");
      check(!package_running("", paths.proc_root), "空包名不应命中");
    }
    // 12.9 缓存：TTL 内不重扫（空结果也缓存），过期后重扫
    {
      TopAppCache cache;
      std::string out;
      const bool hit1 = cache.get(paths, ignore, 1000, 300, &out);
      check(hit1 && out == "com.miHoYo.Yuanshen", "首次扫描应命中，实际 " + out);
      set_pids({103}, false);   // 改成只有桌面
      set_pids({}, true);       // tasks 也要清掉（12.6 留下的 104）
      const bool hit2 = cache.get(paths, ignore, 1100, 300, &out);
      check(hit2 && out == "com.miHoYo.Yuanshen", "TTL 内应沿用缓存，实际 " + out);
      const bool hit3 = cache.get(paths, ignore, 1400, 300, &out);
      check(hit3 && out == "com.oppo.launcher",
            "TTL 过期后应重扫，Kin 语义下返回桌面包名");
      bool saw_black = false;
      cache.get(paths, ignore, 1500, 300, &out, &saw_black);
      check(saw_black, "缓存也应记住黑名单标记");
    }
    // 12.10 包名/黑名单纯函数
    {
      check(valid_package_name("com.a.b"), "合法包名应通过");
      check(valid_package_name("nodot"), "Kin 不要求点号，纯字母应通过");
      check(!valid_package_name("a/b"), "斜杠应拒绝");
      check(!valid_package_name(""), "空串应拒绝");
      check(!valid_package_name(".com.a"), "段首为点应拒绝");
      check(!valid_package_name("com..a"), "空段应拒绝");
      check(!valid_package_name("com.1a"), "段首数字应拒绝");
      check(!valid_package_name("com.a-1"), "连字符应拒绝");
      check(!valid_package_name("com._x1"), "段首下划线应拒绝");
      check(valid_package_name("a.b_c.D1"), "字母开头段应通过");
      check(foreground_blacklisted("com.oppo.launcher"), "桌面应进黑名单");
      check(foreground_blacklisted("com.baidu.input_huawei"), "input_ 前缀应进黑名单");
      check(foreground_blacklisted("com.android.systemui"), "systemui 应进黑名单");
      check(!foreground_blacklisted("com.miHoYo.Yuanshen"), "游戏不应进黑名单");
    }
    // 12.11 PresenceCache：TTL 内不重扫 /proc
    {
      PresenceCache pc;
      check(pc.alive("com.miHoYo.Yuanshen", paths.proc_root, 1000, 2000),
            "存活缓存首次应命中");
      std::error_code ec2;
      fs::remove_all(root / "proc" / "104", ec2);   // 进程"退出"
      check(pc.alive("com.miHoYo.Yuanshen", paths.proc_root, 2000, 2000),
            "TTL 内应沿用缓存（不重扫）");
      check(!pc.alive("com.miHoYo.Yuanshen", paths.proc_root, 4000, 2000),
            "TTL 过期后重扫应判不在");
    }
    // 12.12 多个包同时在 top-app：Kin getTopAppFast 取最后一个合法包名
    add_proc(107, "com.tencent.mm");
    add_proc(108, "com.miHoYo.Yuanshen");
    set_pids({107, 108}, false);
    set_pids({}, true);
    {
      const auto r = scan_top_app(paths, ignore);
      check(r.best == "com.miHoYo.Yuanshen" && !r.ambiguous,
            "Kin 语义取列表中最后一个包，实际 " + r.best);
    }
    {
      const auto r = scan_top_app(paths, ignore, "com.miHoYo.Yuanshen");
      check(r.want_found, "want 在列表中时应报告 found");
    }
    {
      const auto r = scan_top_app(paths, ignore, "com.absent.app");
      check(!r.want_found, "want 不在列表中时不应误报");
    }
    {
      TopAppCache cache;
      std::string out;
      bool amb = false;
      const bool hit = cache.get(paths, ignore, 5000, 300, &out, nullptr, &amb);
      check(hit && out == "com.miHoYo.Yuanshen" && !amb,
            "缓存结果应与实时扫描一致");
    }
    // 12.14 Kin 推送文件：只认真实写入的 mtime，陈旧/半截/非法内容一律不用
    {
      namespace fs2 = std::filesystem;
      const fs2::path tf = root / "topapp.txt";
      const long long now = 1790000000000LL;
      auto write_with_age = [&](const std::string& text, long age_sec) {
        std::ofstream f(tf.string(), std::ios::trunc | std::ios::binary);
        f << text;
        f.close();
        struct timespec times[2];
        times[0].tv_sec = static_cast<time_t>((now / 1000) - age_sec);
        times[0].tv_nsec = 0;
        times[1] = times[0];
        ::utimensat(AT_FDCWD, tf.c_str(), times, 0);
      };
      write_with_age("com.tencent.tmgp.sgame\n", 1);
      check(read_fresh_topapp(tf.string(), now, 6000) == "com.tencent.tmgp.sgame",
            "新鲜推送应被采用");
      write_with_age("com.tencent.tmgp.sgame", 60);
      check(read_fresh_topapp(tf.string(), now, 6000).empty(), "过期推送必须作废");
      write_with_age("com.tencent.tmgp.sgame:unity", 1);
      check(read_fresh_topapp(tf.string(), now, 6000) == "com.tencent.tmgp.sgame",
            "推送里的进程后缀应剥离");
      write_with_age("com.ten", 1);
      // 截断名与合法包名无法区分；App 端用 tmp+mv 原子替换来避免写一半，
      // 这里只保证读到的必须是合法包名、且内容为空的文件被拒绝。
      check(read_fresh_topapp(tf.string(), now, 6000) == "com.ten",
            "合法短包名按原样接受（截断由写入端原子替换保证）");
      write_with_age("", 1);
      check(read_fresh_topapp(tf.string(), now, 6000).empty(), "空文件必须拒绝");
      std::error_code ec3;
      fs2::remove(tf, ec3);
    }
    // 12.13 cpuset 列表被截断：不能把部分结果当唯一候选
    {
      std::ofstream f(paths.procs, std::ios::trunc);
      for (int i = 0; i < 12000; ++i) f << "111111\n";   // ~84KB > 64KB 上限
      f.close();
      set_pids({}, true);
      const auto r = scan_top_app(paths, ignore);
      check(r.ambiguous && r.best.empty(), "截断的 cpuset 列表应标记 ambiguous、不给 best");
    }
    fs::remove_all(root, ec);
  }

  if (g_fail == 0) std::printf("foreground_tests: OK\n");
  else std::printf("foreground_tests: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
