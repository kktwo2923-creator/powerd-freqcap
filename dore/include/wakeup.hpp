// 事件唤醒层：inotify + poll，替代主循环里的 50ms 分片睡眠。
//
// 背景（参考 AZenith archdaemon 的 ipc/poll 设计）：
//   - 旧实现每轮用 `for (slept=0; slept<sleep_ms; slept+=50) sleep_for(50ms)`
//     等下一次采样，一次 2s 的周期要醒 40 次，深睡/挂起场景纯属白耗电；
//   - 配置改动、游戏名单、App 回写的前台包名都只能等下一轮，最坏延迟一个周期。
// 现在：一次 poll 阻塞到「下一采样点」或「任何一个被监听的节点变化」，
// 信号（SIGTERM/SIGHUP）会以 EINTR 打断 poll，退出延迟也更短。
#pragma once

#include <string>
#include <vector>

namespace powerd {

class Wakeup {
 public:
  enum Event {
    kNone = 0,
    kConfig = 1 << 0,   // 配置文件被改写/替换
    kGames = 1 << 1,    // games.txt 被改写/替换
    kAppFg = 1 << 2,    // run/app_fg 被外部（App）刷新
    kCmd = 1 << 3,      // run/cmd 出现新命令
  };

  Wakeup() = default;
  ~Wakeup();
  Wakeup(const Wakeup&) = delete;
  Wakeup& operator=(const Wakeup&) = delete;

  // 监听单个文件。文件此刻不存在也保留监听项，等它出现时再挂上
  // （首次出现会立刻产生一次对应事件，命令文件正是靠这个语义工作的）。
  bool watch_file(const std::string& path, int tag);

  // 阻塞至多 timeout_ms（<0 = 永久）。返回 Event 位掩码；超时或被信号打断返回 kNone。
  int wait(int timeout_ms);

  bool ok() const { return fd_ >= 0; }
  size_t watch_count() const { return watches_.size(); }

 private:
  struct Watch {
    int wd = -1;
    std::string path;
    int tag = 0;
    bool present = false; // 上次挂载时文件是否存在（不存在 -> 出现时补一次事件）
  };

  // rename 覆盖（tmp + rename 的原子写）会让旧 inode 的 watch 失效（IN_IGNORED）。
  // 每次 wait 前重挂失效项；「原先不存在的文件刚刚出现」本身也算一次事件。
  int rearm();

  int fd_ = -1;
  std::vector<Watch> watches_;
};

}  // namespace powerd
