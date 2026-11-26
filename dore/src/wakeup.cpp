#include "wakeup.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>

namespace powerd {
namespace {

constexpr uint32_t kMask = IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB |
                           IN_DELETE_SELF | IN_MOVE_SELF;

struct InotifyEvent {
  int32_t wd;
  uint32_t mask;
  uint32_t cookie;
  uint32_t len;
};

}  // namespace

Wakeup::~Wakeup() {
  if (fd_ >= 0) ::close(fd_);
}

bool Wakeup::watch_file(const std::string& path, int tag) {
  if (path.empty()) return false;
  if (fd_ < 0) {
    fd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd_ < 0) return false;
  }
  for (auto& w : watches_) {
    if (w.path == path) {
      w.tag = tag;             // 已挂过：只更新语义，不重复 add
      return true;
    }
  }
  Watch w;
  w.path = path;
  w.tag = tag;
  w.wd = ::inotify_add_watch(fd_, path.c_str(), kMask);
  w.present = w.wd >= 0;       // 文件还不存在时先记着，rearm() 会重试
  watches_.push_back(w);
  return w.wd >= 0;
}

int Wakeup::rearm() {
  if (fd_ < 0) return kNone;
  int fired = kNone;
  for (auto& w : watches_) {
    if (w.wd >= 0) continue;
    const int wd = ::inotify_add_watch(fd_, w.path.c_str(), kMask);
    if (wd < 0) {
      // 文件被删了（或者还没出现）：下次 wait 再试
      w.present = false;
      continue;
    }
    w.wd = wd;
    if (!w.present) {
      // 从「文件不存在」变成「挂上了」：它刚刚被创建，
      // 对 run/cmd 就是一条新命令，对 app_fg 就是一次外部刷新。
      // inode 被 rename 覆盖（present 仍为 true）不补事件，避免自己写自己唤醒。
      w.present = true;
      fired |= w.tag;
    }
  }
  return fired;
}

int Wakeup::wait(int timeout_ms) {
  if (fd_ < 0) return kNone;
  int events = rearm();

  pollfd pfd{fd_, POLLIN, 0};
  const int rc = ::poll(&pfd, 1, timeout_ms);
  if (rc <= 0) return events;   // 0 = 超时，-1 = EINTR（信号）
  if ((pfd.revents & POLLIN) == 0) return events;

  alignas(8) unsigned char buf[4096];
  for (;;) {
    const ssize_t n = ::read(fd_, buf, sizeof(buf));
    if (n <= 0) break;         // EAGAIN：本次事件读完了
    size_t off = 0;
    while (off + sizeof(InotifyEvent) <= static_cast<size_t>(n)) {
      InotifyEvent ev;
      std::memcpy(&ev, buf + off, sizeof(ev));
      off += sizeof(ev) + ev.len;
      for (auto& w : watches_) {
        if (w.wd != ev.wd) continue;
        if (ev.mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) {
          w.wd = -1;            // inode 被替换/删除：下次 wait 前重挂
          events |= w.tag;      // 内容已经变了（rename 覆盖写），立刻通知调用方
        } else {
          events |= w.tag;
        }
        break;
      }
    }
  }
  return events;
}

}  // namespace powerd
