// 平台适配层测试：shell_popen/shell_pclose 必须走 /system/bin/sh（回退 /bin/sh），
// 不能依赖 libc 默认的 /bin/sh —— 那是 glibc 的行为，在部分 Android 上不存在。
#include <cstdio>
#include <string>

#include "platform_adapters.hpp"

namespace {
int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) { std::printf("FAIL: %s\n", what.c_str()); ++g_fail; }
}
}  // namespace

int main() {
  using namespace powerd;

  // 1) 基本 stdout 捕获
  {
    std::FILE* f = shell_popen("printf 'hello'");
    check(f != nullptr, "shell_popen 应返回可读 FILE*");
    std::string out;
    if (f) {
      char buf[64];
      while (std::fgets(buf, sizeof(buf), f)) out += buf;
      shell_pclose(f);
    }
    check(out == "hello", "捕获 stdout，实际 [" + out + "]");
  }

  // 2) 多行输出（dumpsys/ls 解析都依赖这个）
  {
    std::FILE* f = shell_popen("printf 'a\\nb\\n'");
    int lines = 0;
    if (f) {
      char buf[64];
      while (std::fgets(buf, sizeof(buf), f)) ++lines;
      shell_pclose(f);
    }
    check(lines == 2, "多行捕获，实际 " + std::to_string(lines));
  }

  // 3) 退出码不为 0 也要能拿到输出（grep -m1 常见）
  {
    std::FILE* f = shell_popen("printf 'ok'; exit 3");
    std::string out;
    if (f) {
      char buf[64];
      while (std::fgets(buf, sizeof(buf), f)) out += buf;
      shell_pclose(f);
    }
    check(out == "ok", "非零退出码仍能读到输出，实际 [" + out + "]");
  }

  // 4) 命令不存在不该崩，返回空输出
  {
    std::FILE* f = shell_popen("/nonexistent/binary 2>/dev/null");
    std::string out;
    if (f) {
      char buf[64];
      while (std::fgets(buf, sizeof(buf), f)) out += buf;
      shell_pclose(f);
    }
    check(out.empty(), "命令不存在时输出为空");
  }

  if (g_fail == 0) { std::printf("platform_adapter_tests: OK\n"); return 0; }
  std::printf("platform_adapter_tests: %d FAILED\n", g_fail);
  return 1;
}
