// 回归测试：退出恢复必须使用“启动时快照”的 current_max，而不是被控制器/执行器改写后的值。
//
// 复现真机 bug：main.cpp 曾先调用 aux.init_policies()（会写初始 cap），
// 之后才记录 originals，导致退出时恢复的是已修改值，而不是启动时的 current_max。
//
// 本测试用假 sysfs 树直接驱动真实的 discover_cpu_policies + SysfsExecutor：
//   1. 初始 scaling_max_freq = 900000（硬件上限 1000000，二者不同）
//   2. 模拟控制器写入（把 scaling_max_freq 改成 600000）
//   3. 退出恢复：使用启动快照 900000 进行恢复
//   4. 断言最终 scaling_max_freq == 900000
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "logger.hpp"
#include "planner.hpp"
#include "sampler.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& msg) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::printf("[FAIL] %s\n", msg.c_str());
  } else {
    std::printf("[ OK ] %s\n", msg.c_str());
  }
}

bool write_file(const std::string& path, const std::string& content) {
  std::ofstream f(path);
  if (!f) return false;
  f << content;
  return static_cast<bool>(f);
}

std::string read_file(const std::string& path) {
  std::ifstream f(path);
  if (!f) return "";
  std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}

bool make_dir(const std::string& path) {
  return ::mkdir(path.c_str(), 0755) == 0;
}

// 建立假 cpufreq 树：policy0 / policy3
// 初始 scaling_max_freq = 900000，硬件上限 = 1000000（刻意不相等）
std::string make_fake_sysfs(const std::string& root) {
  const char* policies[] = {"policy0", "policy3"};
  for (const char* p : policies) {
    const std::string base = root + "/" + p;
    make_dir(base);
    write_file(base + "/scaling_available_frequencies", "1000000 900000 800000 700000 600000\n");
    write_file(base + "/cpuinfo_max_freq", "1000000\n");
    write_file(base + "/cpuinfo_min_freq", "600000\n");
    write_file(base + "/scaling_min_freq", "600000\n");
    write_file(base + "/scaling_governor", "schedutil\n");
    // 初始 max 低于硬件 max：模拟系统/其他服务预先设置的限频上限
    write_file(base + "/scaling_max_freq", "900000\n");
  }
  write_file(root + "/policy0/affected_cpus", "0 1 2 3\n");
  write_file(root + "/policy3/affected_cpus", "4 5 6 7\n");
  return root;
}

}  // namespace

int main() {
  powerd::Logger::instance().set_level(powerd::LogLevel::kError);

  char tmpl[] = "/tmp/powerd_restore_XXXXXX";
  const char* dir = ::mkdtemp(tmpl);
  if (!dir) {
    std::printf("[FAIL] 无法创建临时目录\n");
    return 1;
  }
  const std::string root = std::string(dir) + "/cpufreq";
  make_dir(root);
  make_fake_sysfs(root);

  // ---- 1) 发现 policy，读取启动时的 current_max ----
  std::vector<powerd::CpuPolicy> policies = powerd::discover_cpu_policies(root);
  check(policies.size() == 2, "应发现 2 个 CPU policy，实际 " + std::to_string(policies.size()));

  // 启动快照：必须在任何写入之前捕获
  std::vector<powerd::PolicyPlan> originals;
  for (const auto& p : policies) {
    powerd::PolicyPlan pp;
    pp.policy = p.name;
    pp.hardware_max = p.hardware_max;
    pp.aux_cap = p.current_max;
    originals.push_back(pp);
  }
  check(originals.size() == 2, "原始快照应包含 2 个 policy");
  check(originals[0].hardware_max == 1000000, "硬件上限应为 1000000，实际 " +
                                                std::to_string(originals[0].hardware_max));
  check(originals[0].aux_cap == 900000,
        "启动快照 current_max 应为 900000（初始 max 非硬件 max），实际 " +
            std::to_string(originals[0].aux_cap));

  // ---- 2) 模拟控制器/执行器在运行中写入更低的 cap ----
  powerd::SysfsExecutor exec(false, root);
  const std::string p0_path = powerd::scaling_max_freq_path("policy0", root);
  const std::string p3_path = powerd::scaling_max_freq_path("policy3", root);
  check(exec.write_max_freq("policy0", 600000, 900000), "应成功写入 policy0=600000");
  check(exec.write_max_freq("policy3", 600000, 900000), "应成功写入 policy3=600000");
  check(read_file(p0_path) == "600000", "写入后 policy0 应为 600000，实际 " + read_file(p0_path));
  check(read_file(p3_path) == "600000", "写入后 policy3 应为 600000，实际 " + read_file(p3_path));

  // 关键回归点：此时 policies 里的 current_max 已被执行器改写，
  // 若退出恢复使用“当前值”而不是启动快照，就会恢复成 600000。
  for (auto& p : policies) {
    if (p.name == "policy0" || p.name == "policy3") p.current_max = 600000;
  }

  // ---- 3) 退出恢复：必须使用启动快照 ----
  for (const auto& o : originals) {
    if (o.aux_cap > 0) exec.restore_max_freq(o.policy, o.aux_cap);
  }

  check(read_file(p0_path) == "900000",
        "退出后 policy0 应恢复为启动快照 900000，实际 " + read_file(p0_path));
  check(read_file(p3_path) == "900000",
        "退出后 policy3 应恢复为启动快照 900000，实际 " + read_file(p3_path));
  check(read_file(p0_path) != "1000000",
        "退出后不应恢复为硬件上限 1000000（那是启动快照之外的错误来源）");

  // ---- 4) 对照：若错误地使用“当前值”恢复，会得到 600000 ----
  // 断言快照与当前值确实不同，从而本测试具备回归鉴别力。
  check(originals[0].aux_cap != 600000,
        "启动快照必须与运行期写入值不同，否则测试无鉴别力");

  // ---- 5) 只写 max：scaling_min_freq 任何情况下都不许被改 ----
  // v1.3.3 曾经为了让 max 写进去把 min 一起压下来，用户看到的是「CPU 最小频率也被改了」。
  // 现在的契约：min 高于目标就跳过本轮（只记一条日志），min 一律不动。
  {
    const std::string min0 = root + "/policy0/scaling_min_freq";
    write_file(min0, "900000\n");
    write_file(p0_path, "1000000\n");
    const bool ok = exec.write_max_freq("policy0", 600000, 1000000);
    check(!ok, "min 高于目标时应跳过写入（不改 min 换取写入成功）");
    check(read_file(p0_path) == "1000000", "跳过时 max 不应被改，实际 " + read_file(p0_path));
    check(read_file(min0) == "900000",
          "跳过时 min 必须保持原值 900000，实际 " + read_file(min0));

    // 同样目标重复请求不应刷屏（走 fail_logged_ 去重），但状态仍然一致
    exec.write_max_freq("policy0", 600000, 1000000);
    check(read_file(min0) == "900000", "重复请求后 min 仍为 900000，实际 " + read_file(min0));

    // min 降到目标以下后，写入正常成功，且 min 依旧不被我们改动
    write_file(min0, "384000\n");
    check(exec.write_max_freq("policy0", 600000, 1000000), "min 低于目标时应成功写入 max");
    check(read_file(p0_path) == "600000", "max 应写到 600000，实际 " + read_file(p0_path));
    check(read_file(min0) == "384000",
          "写入成功后 min 必须还是 384000（我们只写 max），实际 " + read_file(min0));

    // 还原同样只写 max
    exec.restore_max_freq("policy0", 1000000);
    check(read_file(p0_path) == "1000000", "还原后 max 应为 1000000，实际 " + read_file(p0_path));
    check(read_file(min0) == "384000", "还原后 min 仍不应被动过，实际 " + read_file(min0));
  }

  // 清理
  for (const char* p : {"policy0", "policy3"}) {
    ::unlink((root + "/" + p + "/scaling_available_frequencies").c_str());
    ::unlink((root + "/" + p + "/cpuinfo_max_freq").c_str());
    ::unlink((root + "/" + p + "/cpuinfo_min_freq").c_str());
    ::unlink((root + "/" + p + "/scaling_min_freq").c_str());
    ::unlink((root + "/" + p + "/scaling_governor").c_str());
    ::unlink((root + "/" + p + "/scaling_max_freq").c_str());
    ::unlink((root + "/" + p + "/affected_cpus").c_str());
    ::rmdir((root + "/" + p).c_str());
  }
  ::rmdir(root.c_str());
  ::rmdir(dir);

  std::printf("%s: %d checks, %d failures\n", g_failures == 0 ? "PASS" : "FAIL", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
