// 事件唤醒层单测：改文件 / 新建命令文件 / 超时 三种路径。
// 用 assert + stderr 输出，失败时 ctest 能直接看到哪一行。
#include "wakeup.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#include <unistd.h>

namespace {

// Release 构建里 assert 会被 NDEBUG 掉，测试必须用自己的 CHECK。
#define CHECK(cond)                                                      \
  do {                                                                   \
    if (!(cond)) {                                                       \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      return 1;                                                          \
    }                                                                    \
  } while (0)

void write_file(const std::string& path, const std::string& content, bool append) {
  std::ofstream f(path, append ? (std::ios::app) : (std::ios::trunc));
  f << content;
}

}  // namespace

int main() {
  char tmpl[] = "/tmp/pw_wakeup_XXXXXX";
  char* dir_raw = ::mkdtemp(tmpl);
  CHECK(dir_raw != nullptr);
  const std::string dir(dir_raw);
  const std::string cfg = dir + "/powerd.conf";
  const std::string cmd = dir + "/cmd";

  write_file(cfg, "AUX_ENABLED=0\n", false);

  powerd::Wakeup w;
  

  const bool watched_cfg = w.watch_file(cfg, powerd::Wakeup::kConfig);
  const bool watched_cmd = w.watch_file(cmd, powerd::Wakeup::kCmd);  // 文件还不存在
  CHECK(watched_cfg);
  (void)watched_cmd;

  if (!w.ok()) {
    std::printf("inotify 不可用，跳过事件断言\n");
    return 0;
  }

  // 1) 已存在文件被追加：应立即产生 kConfig
  {
    write_file(cfg, "SCENE_ENABLED=0\n", true);
    int ev = 0;
    for (int i = 0; i < 10 && (ev & powerd::Wakeup::kConfig) == 0; ++i) ev |= w.wait(200);
    CHECK((ev & powerd::Wakeup::kConfig) != 0);
  }

  // 2) 不存在的 cmd 被创建：rearm 后应产生 kCmd（最多等到下一次 wait）
  {
    write_file(cmd, "probe\n", false);
    int ev = 0;
    for (int i = 0; i < 10 && (ev & powerd::Wakeup::kCmd) == 0; ++i) ev |= w.wait(200);
    CHECK((ev & powerd::Wakeup::kCmd) != 0);
  }

  // 3) 无变化时应超时返回 0，而不是忙返回
  {
    const auto t0 = std::chrono::steady_clock::now();
    const int ev = w.wait(150);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    CHECK(ev == powerd::Wakeup::kNone);
    CHECK(ms >= 120);   // 确实睡够了，没有被误唤醒
  }

  // 4) rename 覆盖写（tmp + rename 的原子写）也要有事件
  {
    write_file(dir + "/cfg.tmp", "AUX_ENABLED=1\n", false);
    CHECK(::rename((dir + "/cfg.tmp").c_str(), cfg.c_str()) == 0);
    int ev = 0;
    for (int i = 0; i < 10 && (ev & powerd::Wakeup::kConfig) == 0; ++i) ev |= w.wait(200);
    CHECK((ev & powerd::Wakeup::kConfig) != 0);
  }

  ::unlink(cfg.c_str());
  ::unlink(cmd.c_str());
  ::rmdir(dir.c_str());
  std::printf("wakeup tests passed\n");
  return 0;
}
