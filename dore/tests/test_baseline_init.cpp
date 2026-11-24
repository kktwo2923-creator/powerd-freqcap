// 基线内核参数（[BASELINE_INIT]）回归测试。
//
// 守的坑：
//   1. 段外标量（EXT_SCH_LOG = 0）被当成节点写 -> 往 /proc/sys 乱写；
//   2. 多值节点（input_boost_freq=864000 0 0 0 0 0 0 0）写入时被 trim 掉空格；
//   3. 允许写任意路径（/etc/passwd）—— 越权写入；
//   4. 退出不还原，内核参数被永久改掉；
//   5. dry-run 仍然落盘。
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>

#include "baseline_init.hpp"

using namespace powerd;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

std::string read_file(const std::string& path) {
  std::ifstream in(path);
  if (!in) return "";
  std::string s, line;
  while (std::getline(in, line)) s += line;
  return s;
}

void write_file(const std::string& path, const std::string& v) {
  std::ofstream f(path, std::ios::trunc);
  f << v;
}

}  // namespace

int main() {
  // ---- 1) 解析：段内路径 / 段外标量忽略 / 多值保留空格 ----
  {
    const char* text =
        "EXT_SCH_LOG = 0\n"
        "\n"
        "# EAS/WALT 设置\n"
        "[BASELINE_INIT]\n"
        "/proc/sys/kernel/sched_energy_aware=1\n"
        "/proc/sys/walt/sched_min_task_util_for_uclamp=10\n"
        "/proc/sys/walt/input_boost/input_boost_freq=864000 0 0 0 0 0 0 0\n"
        "/proc/sys/walt/input_boost/input_boost_ms=80\n";
    const auto es = parse_baseline_text(text);
    check(es.size() == 4, "应解析出 4 条（段外标量被忽略），实际 " + std::to_string(es.size()));
    bool freq_ok = false;
    for (const auto& e : es) {
      if (e.path == "/proc/sys/walt/input_boost/input_boost_freq") {
        freq_ok = (e.value == "864000 0 0 0 0 0 0 0");
      }
      check(e.path.front() == '/', "条目必须是节点路径");
    }
    check(freq_ok, "多值节点的空格必须原样保留");

    // 其它段里的路径不进来
    const char* t2 = "[policy.policy0]\n/proc/sys/x/y=1\n[BASELINE_INIT]\n/proc/sys/a/b=2\n";
    const auto es2 = parse_baseline_text(t2);
    check(es2.size() == 1 && es2[0].path == "/proc/sys/a/b", "只取 BASELINE_INIT 段");
  }

  // ---- 2) 路径白名单 ----
  {
    check(baseline_path_allowed("/proc/sys/kernel/x", false), "/proc/sys 默认允许");
    check(!baseline_path_allowed("/sys/devices/x/y", false), "/sys 默认拒绝");
    check(baseline_path_allowed("/sys/devices/x/y", true), "打开 ALLOW_SYS 后允许");
    check(!baseline_path_allowed("/etc/passwd", true), "/etc 无论如何都不允许");
    check(!baseline_path_allowed("/data/adb/x", true), "/data 不允许");
  }

  // ---- 3) 写入 + 记录旧值 + 还原 ----
  {
    const std::string root = "/tmp/powerd-baseline";
    { const int rc = ::system(("rm -rf " + root + " && mkdir -p " + root + "/proc/sys/kernel " +
                               root + "/proc/sys/walt/input_boost").c_str()); (void)rc; }
    write_file(root + "/proc/sys/kernel/sched_energy_aware", "0\n");
    write_file(root + "/proc/sys/walt/input_boost/input_boost_ms", "40\n");

    BaselineOptions opt;
    opt.root = root;
    const std::vector<BaselineEntry> es = {
        {"/proc/sys/kernel/sched_energy_aware", "1"},
        {"/proc/sys/walt/input_boost/input_boost_ms", "80"},
        {"/proc/sys/no_such_dir/no_such_node", "5"},        // 目录都不存在 -> 写失败但不致命
        {"/etc/passwd", "hacked"},                          // 白名单外 -> 跳过
    };
    const auto r = apply_baseline(es, opt);
    check(r.applied == 2, "应成功写 2 条，实际 " + std::to_string(r.applied));
    check(r.failed == 1, "不存在的节点应记 1 条失败，实际 " + std::to_string(r.failed));
    check(r.skipped == 1, "白名单外应跳过 1 条，实际 " + std::to_string(r.skipped));
    check(read_file(root + "/proc/sys/kernel/sched_energy_aware") == "1", "值应写入");
    check(read_file(root + "/proc/sys/walt/input_boost/input_boost_ms") == "80", "第二个值也应写入");

    const auto rr = restore_baseline(r, opt);
    check(rr.applied == 2, "应还原 2 条，实际 " + std::to_string(rr.applied));
    check(read_file(root + "/proc/sys/kernel/sched_energy_aware") == "0", "应还原成 0");
    check(read_file(root + "/proc/sys/walt/input_boost/input_boost_ms") == "40", "应还原成 40");
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
  }

  // ---- 4) dry-run 不落盘 ----
  {
    const std::string root = "/tmp/powerd-baseline-dry";
    { const int rc = ::system(("rm -rf " + root + " && mkdir -p " + root + "/proc/sys/kernel").c_str()); (void)rc; }
    write_file(root + "/proc/sys/kernel/sched_energy_aware", "0\n");
    BaselineOptions opt;
    opt.root = root;
    opt.dry_run = true;
    const std::vector<BaselineEntry> es = {{"/proc/sys/kernel/sched_energy_aware", "1"}};
    const auto r = apply_baseline(es, opt);
    check(r.applied == 1, "dry-run 也应报告 1 条");
    check(read_file(root + "/proc/sys/kernel/sched_energy_aware") == "0", "dry-run 不应改文件");
    { const int rc = ::system(("rm -rf " + root).c_str()); (void)rc; }
  }

  // ---- 5) 真实文件解析（仓库里带的 profiles/baseline_init.conf）----
  {
    // 与 test_profiles 一样：不能硬编码设备路径（否则换环境就全红）
    std::string bfile;
    if (const char* env = std::getenv("POWERD_PROFILE_DIR"); env && *env) {
      bfile = std::string(env) + "/baseline_init.conf";
    } else {
      const char* cands[] = {
          "/sdcard/3/限频/dore/profiles/baseline_init.conf",
          "/storage/emulated/0/3/限频/dore/profiles/baseline_init.conf",
          "../profiles/baseline_init.conf",
          "profiles/baseline_init.conf",
      };
      for (const char* c : cands) {
        std::ifstream probe(c);
        if (probe) { bfile = c; break; }
      }
    }
    const auto es = load_baseline_file(bfile);
    check(es.size() >= 8, "随包 baseline_init.conf 应解析出至少 8 条，实际 " +
                              std::to_string(es.size()));
    bool has_energy = false, has_freq = false;
    for (const auto& e : es) {
      if (e.path == "/proc/sys/kernel/sched_energy_aware" && e.value == "1") has_energy = true;
      if (e.path.find("input_boost_freq") != std::string::npos) has_freq = true;
    }
    check(has_energy, "应包含 sched_energy_aware=1");
    check(has_freq, "应包含 input_boost_freq");
  }

  if (g_fail == 0) std::printf("baseline_init_tests: OK\n");
  else std::printf("baseline_init_tests: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
