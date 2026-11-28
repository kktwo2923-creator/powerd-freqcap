#include "daemon.hpp"
#include "platform_adapters.hpp"

#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <cstring>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <signal.h>

namespace powerd {
namespace {

std::string read_first_line(const std::string& path) {
  std::ifstream in(path);
  std::string line;
  if (in && std::getline(in, line)) return line;
  return std::string();
}

std::string trim(std::string s) {
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return s.substr(b, e - b);
}

bool mkdir_p(const std::string& path) {
  std::string cur;
  for (size_t i = 0; i <= path.size(); ++i) {
    if (i == path.size() || path[i] == '/') {
      if (!cur.empty() && cur != "/") ::mkdir(cur.c_str(), 0755);
    }
    if (i < path.size()) cur += path[i];
  }
  struct stat st;
  return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string exe_path() {
  char buf[4096];
  ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return std::string();
  buf[n] = '\0';
  return std::string(buf);
}

}  // namespace

std::string DaemonManager::proc_starttime(long pid) {
  std::string stat = read_first_line("/proc/" + std::to_string(pid) + "/stat");
  if (stat.empty()) return std::string();
  // 第 22 个字段；comm 字段可能含空格与括号，从最后一个 ')' 之后开始切
  size_t rp = stat.rfind(')');
  if (rp == std::string::npos) return std::string();
  std::istringstream in(stat.substr(rp + 1));
  std::string tok;
  // stat 括号之后第 3 个字段即 starttime（字段 22）
  for (int i = 1; i <= 20; ++i) {
    if (!(in >> tok)) return std::string();
  }
  return tok;
}

DaemonManager::DaemonManager(std::string module_dir, std::string config_path)
    : module_dir_(std::move(module_dir)),
      config_path_(std::move(config_path)),
      run_dir_(module_dir_ + "/run"),
      state_file_(module_dir_ + "/state"),
      status_file_(run_dir_ + "/status"),
      lock_dir_(module_dir_ + "/powerd.lock"),
      pid_file_(lock_dir_ + "/pid") {
  if (module_dir_.empty() || module_dir_ == ".") {
    char cwd[4096];
    if (::getcwd(cwd, sizeof(cwd))) {
      module_dir_ = cwd;
      run_dir_ = module_dir_ + "/run";
      state_file_ = module_dir_ + "/state";
      status_file_ = run_dir_ + "/status";
      lock_dir_ = module_dir_ + "/powerd.lock";
      pid_file_ = lock_dir_ + "/pid";
    }
  }
}

long DaemonManager::read_locked_pid() const {
  std::ifstream in(pid_file_);
  if (!in) return -1;
  long pid = -1;
  std::string st;
  in >> pid >> st;
  if (pid <= 0) return -1;
  if (!st.empty()) {
    std::string cur = proc_starttime(pid);
    // starttime 不匹配说明 PID 被复用，视为未锁定
    if (cur.empty() || cur != st) return -1;
  }
  if (::kill(pid, 0) != 0 && errno != EPERM) return -1;
  return pid;
}

bool DaemonManager::locked_alive() const { return read_locked_pid() > 0; }

bool DaemonManager::acquire_lock() {
  // 先检查现有锁；陈旧锁只清理 pid 文件，保留目录以兼容旧版本布局。
  const long owner = read_locked_pid();
  if (owner > 0 && owner != ::getpid()) return false;
  if (owner < 0) ::unlink(pid_file_.c_str());
  if (!mkdir_p(lock_dir_)) return false;
  // O_EXCL 防止两个启动者同时覆盖 pid 文件；已有陈旧文件已在上面清除。
  const int fd = ::open(pid_file_.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) return false;
  std::string value = std::to_string(::getpid()) + " " + proc_starttime(::getpid()) + "\n";
  const ssize_t n = ::write(fd, value.data(), value.size());
  ::close(fd);
  if (n != static_cast<ssize_t>(value.size())) {
    ::unlink(pid_file_.c_str());
    return false;
  }
  return true;
}

void DaemonManager::release_lock() {
  long pid = read_locked_pid();
  if (pid == ::getpid()) ::unlink(pid_file_.c_str());
}

std::vector<long> DaemonManager::find_core_pids() const {
  std::vector<long> out;
  const std::string self = exe_path();
  // 只匹配纯数字 pid 目录；/proc 下还有 xxx_reg 这类非进程目录。
  // 遍历 /proc 目录而不是 for(pid=1; pid<100000; ++pid)：
  // 后者每次都要做一次失败的 open()，在 Android 上会慢到秒级。
  DIR* dir = ::opendir("/proc");
  if (!dir) return out;
  struct dirent* ent = nullptr;
  while ((ent = ::readdir(dir)) != nullptr) {
    const char* name = ent->d_name;
    if (!name || !*name) continue;
    bool digits = true;
    for (const char* p = name; *p; ++p) {
      if (*p < '0' || *p > '9') { digits = false; break; }
    }
    if (!digits) continue;
    const long pid = ::strtol(name, nullptr, 10);
    if (pid <= 0) continue;

    std::string cmd;
    {
      std::ifstream in("/proc/" + std::string(name) + "/cmdline", std::ios::binary);
      if (in) {
        char buf[4096];
        while (in.read(buf, sizeof(buf)) || in.gcount()) {
          cmd.append(buf, static_cast<size_t>(in.gcount()));
          if (!in) break;
        }
      }
    }
    // cmdline 以 '\0' 分隔；取 argv[0] 并把 '\0' 还原成空格，便于按路径匹配。
    if (cmd.empty()) continue;
    size_t nul = cmd.find('\0');
    std::string argv0 = cmd.substr(0, nul == std::string::npos ? cmd.size() : nul);
    for (char& c : argv0) {
      if (c == '\0') c = ' ';
    }
    argv0 = trim(argv0);
    if (argv0.empty()) continue;

    bool match = false;
    const size_t slash = argv0.find_last_of('/');
    const std::string base = slash == std::string::npos ? argv0 : argv0.substr(slash + 1);
    if (!self.empty() && argv0 == self) {
      match = true;
    } else if (base == "powerd") {
      // 只按可执行文件名匹配，不能按路径子串匹配：
      // 模块目录名 powerd_freqcap 会把同目录的 fgd 也误认成 powerd，
      // 导致 fgd 运行时 powerd 永远认为“已有实例在跑”而起不来。
      if (!module_dir_.empty() && argv0.find(module_dir_) != std::string::npos) match = true;
      else if (self.empty()) match = true;
    }
    if (match) out.push_back(pid);
  }
  ::closedir(dir);
  return out;
}

int DaemonManager::stop_running() {
  int killed = 0;
  long locked = read_locked_pid();
  if (locked > 0) {
    ::kill(locked, SIGTERM);
    ++killed;
  }
  // 兜底清理同路径的残留实例，避免多进程同时写同一批 sysfs 节点
  for (long pid : find_core_pids()) {
    if (pid == ::getpid()) continue;
    if (pid == locked) continue;
    ::kill(pid, SIGTERM);
    ++killed;
  }
  if (killed > 0) {
    auto others_alive = [&]() {
      for (long pid : find_core_pids()) {
        if (pid != ::getpid()) return true;
      }
      return false;
    };
    for (int i = 0; i < 150; ++i) {
      if (!others_alive()) break;
      ::usleep(100 * 1000);
    }
    for (long pid : find_core_pids()) {
      if (pid == ::getpid()) continue;
      ::kill(pid, SIGKILL);
    }
  }
  ::unlink(pid_file_.c_str());
  return killed;
}

bool DaemonManager::already_running() const {
  long pid = read_locked_pid();
  if (pid > 0 && pid != ::getpid()) return true;
  // 锁失效但进程还在（例如异常退出未清锁），按 cmdline 兜底判断
  for (long p : find_core_pids()) {
    if (p != ::getpid()) return true;
  }
  return false;
}

bool DaemonManager::publish(const DaemonState& st) {
  mkdir_p(run_dir_);
  // state 文件：单行状态，api.sh 直接读
  {
    std::ofstream out(state_file_, std::ios::trunc);
    if (!out) return false;
    out << st.state << "\n";
  }
  // run/status：KEY=VALUE，api.sh 按 key 解析
  std::string tmp = status_file_ + ".tmp";
  {
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) return false;
    out << "state=" << st.state << "\n";
    // engine：与 shell 引擎（engine=sh）区分，WebUI/APP 用它显示当前跑的是哪套
    out << "engine=bin\n";
    out << "pid=" << ::getpid() << "\n";
    out << "game_proc=" << st.game_proc << "\n";
    out << "game_pkg=" << st.game_pkg << "\n";
    out << "game_pid=" << st.game_pid << "\n";
    out << "last_seen=" << st.last_seen << "\n";
    out << "gpu_result=" << st.gpu_result << "\n";
    out << "screen=" << st.screen << "\n";
    out << "scene=" << st.scene << "\n";
    out << "soc=" << st.soc << "\n";
    // 扩展字段：智能监控页一次读完，不必再逐项读 sysfs / 日志
    out << "fg=" << st.fg << "\n";
    out << "limit_mode=" << st.limit_mode << "\n";
    out << "aux_mode=" << st.aux_mode << "\n";
    out << "band_pct=" << st.band_pct << "\n";
    out << "util=" << st.util << "\n";
    out << "fps=" << st.fps << "\n";
    out << "cpu_temp=" << st.cpu_temp << "\n";
    out << "batt_temp=" << st.batt_temp << "\n";
    out << "min_lock=" << st.min_lock << "\n";
    out << "takeover=" << st.takeover << "\n";
    out << "strategy=" << st.strategy << "\n";
    out << "smart_state=" << st.smart_state << "\n";
    out << "smart_alpha=" << st.smart_alpha << "\n";
  }
  if (::rename(tmp.c_str(), status_file_.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

DaemonState DaemonManager::read_published() const {
  DaemonState st;
  std::ifstream in(status_file_);
  std::string line;
  while (std::getline(in, line)) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq);
    std::string v = line.substr(eq + 1);
    if (k == "state") st.state = v;
    else if (k == "game_proc") st.game_proc = v;
    else if (k == "game_pkg") st.game_pkg = v;
    else if (k == "game_pid") st.game_pid = v;
    else if (k == "last_seen") st.last_seen = v;
    else if (k == "gpu_result") st.gpu_result = v;
    else if (k == "screen") st.screen = v;
    else if (k == "scene") st.scene = v;
    else if (k == "soc") st.soc = v;
    else if (k == "fg") st.fg = v;
    else if (k == "limit_mode") st.limit_mode = v;
    else if (k == "aux_mode") st.aux_mode = v;
    else if (k == "band_pct") st.band_pct = v;
    else if (k == "util") st.util = v;
    else if (k == "fps") st.fps = v;
    else if (k == "cpu_temp") st.cpu_temp = v;
    else if (k == "batt_temp") st.batt_temp = v;
    else if (k == "min_lock") st.min_lock = v;
    else if (k == "takeover") st.takeover = v;
    else if (k == "strategy") st.strategy = v;
    else if (k == "smart_state") st.smart_state = v;
    else if (k == "smart_alpha") st.smart_alpha = v;
  }
  if (st.soc.empty()) st.soc = detect_soc_model();
  return st;
}

std::string detect_soc_model() {
  auto prop = [](const char* k) -> std::string {
    std::string cmd = "getprop ";
    cmd += k;
    cmd += " 2>/dev/null";
    FILE* f = shell_popen(cmd.c_str());
    if (!f) return std::string();
    char buf[256] = {0};
    if (!fgets(buf, sizeof(buf), f)) {
      shell_pclose(f);
      return std::string();
    }
    shell_pclose(f);
    return trim(buf);
  };
  std::string s = prop("ro.soc.model");
  if (s.empty()) s = prop("ro.board.platform");
  if (s.empty()) s = prop("ro.product.model");
  return s;
}

}  // namespace powerd
