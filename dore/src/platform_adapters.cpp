#include "platform_adapters.hpp"

#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <cstdio>
#include <map>
#include <string>
#include <cstdlib>
namespace powerd {
std::string EnvironmentForegroundProvider::current_package() const { const char* p=std::getenv(variable_.c_str()); return p?p:""; }
ExecutorResult DryRunGovernorExecutor::set(const std::string& n,const std::string& v){ops_.push_back(n+"="+v);return {true,true,"dry-run governor"};}
ExecutorResult DryRunGpuExecutor::set(const std::string& n,const std::string& v){ops_.push_back(n+"="+v);return {true,true,"dry-run gpu"};}

// ---------------------------------------------------------------- shell 执行
namespace {
std::map<std::FILE*, pid_t>& shell_children() {
  static std::map<std::FILE*, pid_t> m;
  return m;
}
}  // namespace

std::FILE* shell_popen(const std::string& cmd) {
  int fds[2];
  if (::pipe(fds) != 0) return nullptr;
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(fds[0]);
    ::close(fds[1]);
    return nullptr;
  }
  if (pid == 0) {
    ::close(fds[0]);
    ::dup2(fds[1], STDOUT_FILENO);
    if (fds[1] != STDOUT_FILENO) ::close(fds[1]);
    const int devnull = ::open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
      ::dup2(devnull, STDERR_FILENO);
      ::close(devnull);
    }
    // 关闭从父进程继承的其它 fd。否则并发 shell_popen 时，A 的子进程会持有
    // B 管道的写端，B 的 pclose 永远等不到 EOF（读循环挂死），而且 fork 出去的
    // 外壳进程会一直吊着主进程的日志/状态文件句柄。
    for (int fd = 3; fd < 1024; ++fd) ::close(fd);
    ::execl("/system/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char*>(nullptr));
    ::execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  ::close(fds[1]);
  std::FILE* f = ::fdopen(fds[0], "r");
  if (!f) {
    ::close(fds[0]);
    int st = 0;
    ::waitpid(pid, &st, 0);
    return nullptr;
  }
  shell_children()[f] = pid;
  return f;
}

int shell_pclose(std::FILE* f) {
  if (!f) return -1;
  pid_t pid = -1;
  auto it = shell_children().find(f);
  if (it != shell_children().end()) {
    pid = it->second;
    shell_children().erase(it);
  }
  std::fclose(f);
  if (pid <= 0) return -1;
  int st = 0;
  while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
  }
  return st;
}
}
