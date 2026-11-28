#include <cstdio>
#include <string>

#include "mod_path.hpp"

using namespace powerd;

namespace {
int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}
}  // namespace

int main() {
  check(resolve_mod_path("/data/adb/modules/powerd_freqcap", "run/fas") ==
            "/data/adb/modules/powerd_freqcap/run/fas",
        "相对路径应拼到模块目录");
  check(resolve_mod_path("/mod", "/run/powerd-fas") == "/run/powerd-fas",
        "绝对路径保持不变");
  check(strip_pkg_process_suffix("com.example.game:ui") == "com.example.game",
        "应去掉 :process 后缀");
  check(strip_pkg_process_suffix("com.example.game") == "com.example.game",
        "无后缀保持不变");
  if (g_fail == 0) std::printf("test_mod_path: OK\n");
  return g_fail == 0 ? 0 : 1;
}
