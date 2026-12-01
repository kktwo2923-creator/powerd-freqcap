// powerd-core: 自适配动态限频 v1.2.5 C++ 初版核心
// 功能：配置白名单解析 / /proc/stat 按 policy 负载采样 /
//       AUX 3:1 平滑 + 阈值 + 最小驻留 / CPU policy 频率表读取 /
//       统一 scaling_max_freq 写入（支持 dry-run）/ SIGTERM 优雅退出 / 日志
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <thread>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string>
#include <sstream>
#include <iomanip>
#include <iterator>
#include <set>
#include <cctype>
#include <vector>

#include "aux_controller.hpp"
#include "daemon.hpp"
#include "fas_fps.hpp"
#include "adaptive_band.hpp"
#include "baseline_init.hpp"
#include "foreground_watcher.hpp"
#include "foreground_cpuset.hpp"
#include "games_json.hpp"
#include "games_union.hpp"
#include "scene_limiter.hpp"
#include "scene_like_controller.hpp"
#include "smart_mode.hpp"
#include "thread_util.hpp"
#include "config.hpp"
#include "game_state.hpp"
#include "gpu_control.hpp"
#include "logger.hpp"
#include "platform_adapters.hpp"
#include "planner.hpp"
#include "sampler.hpp"
#include "soc_profile.hpp"
#include "takeover.hpp"
#include "mod_path.hpp"
#include "thermal_trend.hpp"
#include "wakeup.hpp"
#include "version.hpp"

namespace {

std::atomic<bool> g_stop{false};
bool g_screen_off = false;
std::atomic<bool> g_reload{false};
// inotify 事件置位：games.txt 变更 / App 刷新了 run/app_fg / run/cmd 有新命令。
std::atomic<bool> g_games_reload{false};
std::atomic<bool> g_probe_now{false};

// run/cmd：App / WebUI / 脚本请求守护立刻做一件事（一次性命令文件，处理完即删）。
//   reload — 等价于 SIGHUP，重新加载配置
//   probe  — 立刻重探前台（切游戏后不必等下一个采样周期）
static void handle_cmd_file(const std::string& mod_dir) {
  const std::string path = mod_dir + "/run/cmd";
  std::ifstream f(path);
  if (!f) return;
  std::string cmd;
  std::getline(f, cmd);
  f.close();
  // 截断而不是 unlink：保留同一个 inode，inotify watch 一直有效，
  // 下一次 `echo probe > run/cmd` 立刻触发（不会丢一个采样周期的延迟）。
  { std::ofstream t(path, std::ios::trunc); }
  while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == ' ' || cmd.back() == '\n')) cmd.pop_back();
  size_t b = 0;
  while (b < cmd.size() && (cmd[b] == ' ' || cmd[b] == '\t')) ++b;
  cmd = cmd.substr(b);
  if (cmd == "reload") {
    g_reload.store(true);
    powerd::Logger::instance().info("run/cmd：收到 reload");
  } else if (cmd == "probe") {
    g_probe_now.store(true);
    powerd::Logger::instance().info("run/cmd：收到 probe");
  } else if (!cmd.empty()) {
    powerd::Logger::instance().warn("run/cmd：未知命令 " + cmd);
  }
}

void on_sigterm(int) { g_stop.store(true); }
void on_sighup(int) { g_reload.store(true); }

long now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

class ConfigLikeAdapter final : public powerd::ConfigLike {
 public:
  explicit ConfigLikeAdapter(const powerd::ConfigLoader& c) : c_(c) {}
  bool has(const std::string& k) const override { return c_.has(k); }
  long get_long(const std::string& k, long d) const override { return c_.get_long(k, d); }
  double get_double(const std::string& k, double d) const override { return c_.get_double(k, d); }
  bool get_bool(const std::string& k, bool d) const override { return c_.get_bool(k, d); }
  std::string get_str(const std::string& k, const std::string& d) const override {
    return c_.get_str(k, d);
  }
 private:
  const powerd::ConfigLoader& c_;
};


namespace {

// 后台化：双 fork + setsid + 重定向标准流。
// KSU/APatch 的 exec 会话结束时会给子进程发 HUP/TERM，
// 不脱离会话的话守护刚起来就被带走（APP/WebUI 点重启表现为失败）。
bool daemonize(const std::string& module_dir, const std::string& log_path, int* ready_fd) {
  int fds[2] = {-1, -1};
  if (::pipe(fds) != 0) return false;
  pid_t pid = fork();
  if (pid < 0) { ::close(fds[0]); ::close(fds[1]); return false; }
  if (pid > 0) {
    ::close(fds[1]);
    pollfd pfd{fds[0], POLLIN, 0};
    char buf[256] = {0};
    const int pr = ::poll(&pfd, 1, 20000);
    const ssize_t n = pr > 0 ? ::read(fds[0], buf, sizeof(buf) - 1) : -1;
    ::close(fds[0]);
    if (n > 0 && std::strncmp(buf, "READY ", 6) == 0) {
      long daemon_pid = 0;
      if (std::sscanf(buf + 6, "%ld", &daemon_pid) == 1 && daemon_pid > 0)
        std::cout << "started=" << daemon_pid << std::endl;
      else
        std::cout << "started=" << pid << std::endl;
      std::cout.flush();
      _exit(0);
    }
    std::cerr << "powerd: daemon failed to initialize";
    if (n > 0 && std::strncmp(buf, "ERR ", 4) == 0) std::cerr << ": " << (buf + 4);
    std::cerr << "\n";
    _exit(1);
  }
  ::close(fds[0]);
  if (setsid() < 0) { /* 已经是会话首进程时忽略 */ }
  signal(SIGHUP, SIG_IGN);
  pid_t pid2 = fork();
  if (pid2 < 0) { ::close(fds[1]); return false; }
  if (pid2 > 0) _exit(0);

  *ready_fd = fds[1];
  if (!module_dir.empty()) { if (chdir(module_dir.c_str()) != 0) { /* 保持原目录 */ } }
  int devnull = open("/dev/null", O_RDONLY);
  if (devnull >= 0) { dup2(devnull, STDIN_FILENO); close(devnull); }
  const std::string lp = log_path.empty() ? (module_dir + "/powerd.log") : log_path;
  int logfd = open(lp.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (logfd >= 0) {
    dup2(logfd, STDOUT_FILENO);
    dup2(logfd, STDERR_FILENO);
    if (logfd > STDERR_FILENO) close(logfd);
  }
  return true;
}

}  // namespace

void daemon_notify(int fd, const std::string& message) {
  if (fd < 0) return;
  const std::string line = message + "\n";
  ::write(fd, line.data(), line.size());
  ::close(fd);
}

void print_usage() {
  std::cout <<
      "powerd - 自适配动态限频核心 " POWERD_VERSION " (" + std::to_string(POWERD_VERSION_CODE) + ")\n"
      "用法: powerd [--daemon|--stop|--restart|--status|--probe] [--config PATH] [--dry-run] [--set KEY=VALUE]... [--once]\n"
      "  start|--daemon   服务模式（前台运行，单实例并发布状态）\n"
      "  stop|--stop      停止已运行的服务\n"
      "  restart|--restart 停止后以服务模式启动\n"
      "  status|--status  输出已发布状态\n"
      "  probe|--probe    检查服务是否运行（退出码 0/1）\n"
      "  --config PATH    配置文件（KEY=VALUE 白名单格式）\n"
      "  --games LIST     游戏包列表（逗号分隔，覆盖配置 GAMES/GAMES_FILE）\n"
      "  --dry-run        只计算不写 sysfs\n"
      "  --set KEY=VALUE  覆盖配置项（可多次）\n"
      "  --once           只执行一次采样与规划后退出\n"
      "  --log-level L    debug|info|warn|error\n"
      "  -h, --help       显示帮助\n";
}

}  // namespace


// 写 sysfs 文本节点：先直接写；失败（EROFS/EACCES/0444）则 chmod 0644 后重试，写完还原权限。
// MTK（sugov_ext）等机型把 scaling_governor 设成 0444 或 SELinux 只读，直接 ofstream 一定失败。
static bool write_sysfs_node(const std::string& node, const std::string& val, int* err_out) {
  auto try_write = [&](int* e) -> bool {
    errno = 0;
    std::ofstream f(node);
    if (!f) { if (e) *e = errno; return false; }
    f << val << '\n';
    f.flush();
    if (!f.good()) { if (e) *e = errno ? errno : EIO; return false; }
    return true;
  };
  int e = 0;
  if (try_write(&e)) return true;
  struct stat st {};
  if (stat(node.c_str(), &st) == 0) {
    const mode_t old_mode = st.st_mode & 07777;
    if (chmod(node.c_str(), 0644) == 0) {
      int e2 = 0;
      const bool ok = try_write(&e2);
      chmod(node.c_str(), old_mode);   // 还原原权限，避免留下可写口子
      if (ok) return true;
      e = e2;
    } else {
      e = errno;
    }
  }
  if (err_out) *err_out = e;
  return false;
}


// ── 亮屏 / 充电 / 深度睡眠监管 ────────────────────────────────────────────
// 背光节点为 0 直接判熄屏；AOD 机型熄屏后背光不为 0，退回 dumpsys power
// （最多每 20 秒问一次，避免每轮都 fork system_server）。
static long g_screen_dump_ts = 0;
static bool g_screen_dump_off = false;

bool screen_is_off_now(long now_ms) {
  static int off_streak = 0;
  bool has_bl = false, bl_zero = false;
  // 背光节点名不会变：解析一次就缓存，避免每轮一次 shell_popen("ls ...")
  static std::string cached_name;
  static long name_ts = 0;
  if (cached_name.empty() || now_ms - name_ts > 60000) {
    name_ts = now_ms;
    FILE* d = powerd::shell_popen("ls /sys/class/backlight 2>/dev/null");
    if (d) {
      char buf[128];
      while (fgets(buf, sizeof(buf), d)) {
        std::string t(buf);
        while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
        if (!t.empty()) { cached_name = t; break; }
      }
      powerd::shell_pclose(d);
    }
  }
  const std::string& name = cached_name;
  if (!name.empty()) {
    const std::string bp = "/sys/class/backlight/" + name + "/brightness";
    const std::string v = powerd::read_text_file(bp, "");
    if (!v.empty()) {
      has_bl = true;
      bl_zero = (std::atoi(v.c_str()) == 0);
    }
  }
  // 背光 0 = 一定熄屏（最可靠，也是唯一不需要 fork 的判据）
  if (has_bl && bl_zero) { off_streak = 0; return true; }

  // 背光可读且非 0：可能是亮屏，也可能是 AOD（熄屏后背光仍非 0）。
  // 只有在「背光节点不存在」或「AOD 可疑」时才去问 dumpsys，
  // 而且限流 20 秒（原实现 5 秒一次 + 亮屏也要问，每轮都在 fork system_server）。
  // AOD 机型熄屏后背光仍非 0，只能靠 dumpsys 区分；旧的 20s 节流会让
  // 亮屏后最多 20 秒仍被判熄屏（前台不探测、SCENE_STATIC_PCT 继续生效）。
  // 已知熄屏且背光非 0 时把窗口缩到 3 秒；普通亮屏/无背光仍用 20 秒。
  const long dump_ttl = (has_bl && !bl_zero && g_screen_dump_off) ? 3000 : 20000;
  if (now_ms - g_screen_dump_ts < dump_ttl) {
    if (has_bl && !g_screen_dump_off) return false;
    return g_screen_dump_off;
  }
  g_screen_dump_ts = now_ms;
  bool off = false;
  FILE* p = powerd::shell_popen("dumpsys power 2>/dev/null | grep -m1 mWakefulness=");
  if (p) {
    char buf[256];
    while (fgets(buf, sizeof(buf), p)) {
      std::string l(buf);
      if (l.find("Asleep") != std::string::npos || l.find("Dozing") != std::string::npos) off = true;
    }
    powerd::shell_pclose(p);
  }
  if (off) {
    // 熄屏要连续两次确认（20s 间隔，防止 Doze 切换瞬间抖动误判）；
    // 亮屏必须立即生效 —— 原来的方向写反了：亮屏要连续 3 次才算亮，
    // 结果亮屏后 10~15 秒内前台探测被跳过、SCENE_STATIC_PCT 还在生效。
    g_screen_dump_off = true;
    if (++off_streak >= 2) return true;
    return has_bl ? false : true;   // 没有背光可读时按熄屏处理（宁可不探测）
  }
  off_streak = 0;
  g_screen_dump_off = false;
  return false;
}

bool is_charging_now() {
  // 充电状态变化是分钟级事件，没必要每轮扫一遍 /sys/class/power_supply
  static bool cached = false;
  static long cached_ms = 0;
  const long t = now_ms();
  if (cached_ms > 0 && t - cached_ms < 5000) return cached;
  cached_ms = t;
  const std::string dirs[] = {"/sys/class/power_supply"};
  DIR* d = opendir(dirs[0].c_str());
  if (!d) return false;
  bool charging = false;
  struct dirent* e;
  while ((e = readdir(d)) != nullptr) {
    if (e->d_name[0] == '.') continue;
    const std::string base = std::string("/sys/class/power_supply/") + e->d_name;
    const std::string st = powerd::read_text_file(base + "/status", "");
    if (st.find("Charging") != std::string::npos || st.find("Full") != std::string::npos) {
      charging = true;
      break;
    }
    const std::string online = powerd::read_text_file(base + "/online", "");
    if (!online.empty() && std::atoi(online.c_str()) == 1) { charging = true; break; }
  }
  closedir(d);
  cached = charging;
  return charging;
}


// ── 前后台应用探测 ───────────────────────────────────────────────────────
// 之前只有 POWERD_FOREGROUND_PACKAGE 这个测试用的环境变量入口，真机上永远拿不到
// 前台包名 → 游戏态从不触发。这里补上真实探测：优先 dumpsys window displays，
// 拿不到再退回 dumpsys activity activities。每次调用都套 timeout，卡住最多丢一轮。
// 风驰（FAS / hmbird / scx）是否在接管：先看调速器名，再看进程。
// 调速器名单由 POWERD_FENGCHI_GOVERNORS 配置（默认 fengchi,fas_rsv,fengchi_v2），
// 内置 hmbird/scx；进程扫描按 FENGCHI_DETECT_SEC 缓存，避免每 2 秒 fork 一次 ps。
static bool fengchi_active_now(const std::vector<powerd::CpuPolicy>& policies,
                               const powerd::ConfigLoader& cfg, long now, bool force) {
  std::set<std::string> govs{"hmbird", "scx"};
  {
    const std::string list = cfg.get_str("POWERD_FENGCHI_GOVERNORS", "");
    std::string cur;
    for (char ch : list + ",") {
      if (ch == ',' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
        if (!cur.empty()) { govs.insert(cur); cur.clear(); }
      } else {
        cur.push_back(ch);
      }
    }
  }
  for (const auto& p : policies) {
    const std::string g = powerd::read_text_file(p.base_path + "/scaling_governor", "");
    if (govs.count(g) != 0) return true;
  }

  static long proc_ms = 0;
  static bool proc_found = false;
  const long ttl = std::max(3000L, cfg.get_long("FENGCHI_DETECT_SEC", 1) * 1000);
  if (!force && proc_ms > 0 && now - proc_ms < ttl) return proc_found;
  proc_ms = now;
  // 直接扫 /proc/*/cmdline：旧实现 fork 出 `ps` + `grep` 两个进程再走管道，
  // 2 秒一轮的开销在低端机上可见（AZenith 的 sysdaemon 同样只读 /proc）。
  bool found = false;
  DIR* pd = opendir("/proc");
  if (pd != nullptr) {
    struct dirent* pe = nullptr;
    char cbuf[256];
    while (!found && (pe = readdir(pd)) != nullptr) {
      if (pe->d_name[0] < '1' || pe->d_name[0] > '9') continue;
      const std::string cp = std::string("/proc/") + pe->d_name + "/cmdline";
      const int cfd = ::open(cp.c_str(), O_RDONLY | O_CLOEXEC);
      if (cfd < 0) continue;
      const ssize_t cn = ::read(cfd, cbuf, sizeof(cbuf) - 1);
      ::close(cfd);
      if (cn <= 0) continue;
      cbuf[cn] = '\0';
      const std::string argv0(cbuf);   // cmdline 以 '\0' 分隔，string 构造到第一个 NUL
      const size_t slash = argv0.find_last_of('/');
      const std::string base = slash == std::string::npos ? argv0 : argv0.substr(slash + 1);
      if (base.rfind("fas-rs", 0) == 0 || base.rfind("fengchi", 0) == 0) found = true;
    }
    closedir(pd);
  }
  proc_found = found;
  return found;
}

// 前台包名统一来源：<模块>/run/app_fg。格式：epoch pkg sleeping。
// App/脚本引擎读同一份文件；本进程是唯一写入方（原 fgd 守护已合并进来）。
// 本进程最后一次写 run/app_fg 的墙钟秒：用来区分「App 写的」和「自己写的」。
static long g_app_fg_own_write_ts = 0;
// 外部推送（run/app_state）的新鲜窗口：超过即回落到本地检测。
// Kin 用 3×2s 心跳 = 6000ms；这里做成可配，默认一致。
static long g_fg_push_ttl_ms = 6000;
// Kin 的权威前台来源：App 无障碍服务写入的 topapp.txt。
// 两个路径是同一 FUSE 挂载的两个视图，优先 /sdcard，读不到再试 /storage。
// 新鲜度按文件 mtime 判定（只认真实写入），避免无障碍被杀后旧值被永久当成新鲜。
// 本模块自己的无障碍推送（freqcap App 写入），优先级高于 Kin 的同名文件：
// 两者都装了时用本模块自己的，避免互相覆盖；只有装了 Kin 时退回读 Kin 的。
static constexpr const char* kOwnTopAppPath = "/sdcard/Android/FreqCap/topapp.txt";
static constexpr const char* kOwnStorageTopAppPath = "/storage/emulated/0/Android/FreqCap/topapp.txt";
static constexpr const char* kKinTopAppPath = "/sdcard/Android/Kin/topapp.txt";
static constexpr const char* kKinStorageTopAppPath = "/storage/emulated/0/Android/Kin/topapp.txt";

static long long wall_ms_now() {
  struct timespec ts {};
  if (::clock_gettime(CLOCK_REALTIME, &ts) != 0) return static_cast<long long>(::time(nullptr)) * 1000;
  return static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

static std::string read_kin_pushed(long ttl_ms) {
  const long long now = wall_ms_now();
  static const char* kPaths[] = {
      kOwnTopAppPath,
      kOwnStorageTopAppPath,
      kKinTopAppPath,
      kKinStorageTopAppPath,
  };
  for (const char* path : kPaths) {
    const std::string pkg = powerd::read_fresh_topapp(path, now, ttl_ms);
    if (!pkg.empty()) return pkg;
  }
  return {};
}

static bool kin_blacklisted_pkg(const std::string& pkg,
                                const std::set<std::string>& ignore) {
  const std::string p = powerd::strip_pkg_process_suffix(pkg);
  if (p.empty() || p == "android" || p == "com.android.systemui") return true;
  if (ignore.count(p) != 0 || powerd::foreground_blacklisted(p)) return true;
  return false;
}

static void write_app_fg(const std::string& dir, const std::string& pkg, bool sleeping) {
  if (dir.empty() || pkg.empty()) return;
  const std::string path = dir + "/run/app_fg";
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f) return;
    f << static_cast<long>(::time(nullptr)) << ' ' << pkg << ' ' << (sleeping ? 1 : 0) << '\n';
  }
  if (::rename(tmp.c_str(), path.c_str()) == 0) g_app_fg_own_write_ts = static_cast<long>(::time(nullptr));
}

// 外部上报（App / 伴生守护）的统一格式：
//   epoch pkg sleeping [src] [screen=on|off] [charging=0|1] [battery=85] [saver=0]
// 前四个字段与旧版 App 兼容；后面是可选 key=value，可用来免掉 dumpsys power。
struct AppStateFile {
  bool valid = false;
  std::string pkg;
  int sleeping = 0;
  int screen_off = -1;   // -1 未知；1 熄屏；0 亮屏
  int charging = -1;
};

// 解析一个上报文件；require_external=true 时用 mtime 排除本进程自己写的那份。
// 安全边界：run/ 目录可被同机进程写入，app_state 是 root 守护的「绝对信任」输入，
// 必须校验文件属主、包名合法性和枚举字段；任何一项不合法就整份作废。
static bool parse_app_state_file(const std::string& path, bool require_external,
                                 AppStateFile* out) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
  // 只接受 root（守护自身 / App 经 su 写入）拥有的文件
  if (st.st_uid != 0 && st.st_uid != static_cast<uid_t>(::geteuid())) return false;
  std::ifstream f(path);
  if (!f) return false;
  long ts = 0;
  std::string pkg;
  if (!(f >> ts >> pkg)) return false;
  // 包名白名单校验：拒绝 "-"、路径、控制字符等伪造值
  if (!powerd::valid_package_name(pkg)) return false;
  std::string sleep_s;
  int sleeping = 0;
  if (f >> sleep_s) {
    if (sleep_s == "1") sleeping = 1;
    else if (sleep_s == "0") sleeping = 0;
    else return false;   // 非法 sleeping：整份上报作废
  }
  std::string src;
  f >> src;
  int screen = -1, charging = -1;
  std::string tok;
  while (f >> tok) {
    const size_t eq = tok.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = tok.substr(0, eq);
    const std::string v = tok.substr(eq + 1);
    if (k == "screen") {
      if (v == "off" || v == "0") screen = 1;
      else if (v == "on" || v == "1") screen = 0;
      else return false;   // 非法枚举：按「整份上报不可信」作废
    } else if (k == "charging") {
      if (v == "1" || v == "true") charging = 1;
      else if (v == "0" || v == "false") charging = 0;
      else return false;
    }
  }
  if (pkg.empty() || pkg == "-") return false;
  const long now = static_cast<long>(::time(nullptr));
  // 过期数据比没有更危险：超过推送 TTL（默认 6000ms，向上取整到秒）就作废，
  // 回落到 cpuset / last_good。App 心跳要快于此值。
  const long ttl_s = std::max(1L, (g_fg_push_ttl_ms + 999) / 1000);
  if (now < ts || now - ts > ttl_s) return false;
  if (require_external) {
    // 旧通道 run/app_fg 本进程每轮也会写：只有 mtime 晚于自己最后一次写入
    // 才承认是外部写的，否则读回来的就是自己上一轮的值（前台包会冻结）。
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return false;
    if (g_app_fg_own_write_ts > 0 &&
        static_cast<long>(st.st_mtime) <= g_app_fg_own_write_ts) {
      return false;
    }
  }
  out->valid = true;
  out->pkg = pkg;
  out->sleeping = sleeping;
  out->screen_off = screen;
  out->charging = charging;
  return true;
}

// 优先 run/app_state（外部通道，本进程不写）；其次 run/app_fg（旧通道，mtime 去自环）
static AppStateFile read_app_state(const std::string& dir) {
  AppStateFile st;
  if (dir.empty()) return st;
  if (parse_app_state_file(dir + "/run/app_state", false, &st)) return st;
  AppStateFile legacy;
  if (parse_app_state_file(dir + "/run/app_fg", true, &legacy)) return legacy;
  return st;
}

// ── 统一前台检测（Scene N1 的 daemon 层窗口监测，不依赖无障碍）──────────
// 解析/决策在 foreground_watcher.cpp（纯函数，可离线单测），这里只负责：
//   1. 每轮刷新一次窗口栈（限流由调用点控制）；
//   2. 把结果写 run/app_fg，App / 脚本引擎 / 本进程读同一份；
//   3. freeform（小窗/PiP）可见时，游戏态判定要让路（Scene 直接停 FAS）。
static powerd::ForegroundWatcher g_fg_watcher;
// cpuset 快路径使用的忽略名单（与窗口栈 watcher 同一个 FG_IGNORE_PKGS）
static std::set<std::string> g_fg_ignore_pkgs;
// cpuset 路径：默认自动探测（/dev/cpuset → /sys/fs/cgroup），特殊 ROM 可用
// FG_CPUSET_DIR / FG_CPUSET_PROCS / FG_CPUSET_TASKS / FG_PROC_ROOT 覆盖。
// 旧实现硬编码 /dev/cpuset/top-app，cgroup v2 或厂商改挂载点时前台检测会永远读空。
static powerd::CpusetPaths g_fg_paths;
static bool g_fg_cpuset_ok = true;

static bool path_readable(const std::string& p) {
  std::ifstream f(p);
  return static_cast<bool>(f);
}

static void configure_cpuset_paths(const powerd::ConfigLoader& cfg) {
  powerd::CpusetPaths p;
  p.proc_root = cfg.get_str("FG_PROC_ROOT", "/proc");
  const std::string dir = cfg.get_str("FG_CPUSET_DIR", "");
  const std::string procs = cfg.get_str("FG_CPUSET_PROCS", "");
  const std::string tasks = cfg.get_str("FG_CPUSET_TASKS", "");
  if (!dir.empty()) {
    p.procs = dir + "/cgroup.procs";
    p.tasks = dir + "/tasks";
  }
  if (!procs.empty()) p.procs = procs;
  if (!tasks.empty()) p.tasks = tasks;
  if (dir.empty() && procs.empty() && tasks.empty()) {
    static const char* kDirs[] = {
        "/dev/cpuset/top-app",        // Android 旧 cpuset（大多数机型）
        "/sys/fs/cgroup/top-app",     // 部分 ROM 把 cpuset 挂到 cgroup 根
        "/dev/cpuset/foreground",     // 没有 top-app 的机型
        "/sys/fs/cgroup/foreground",
    };
    for (const char* d : kDirs) {
      const std::string base = d;
      if (path_readable(base + "/cgroup.procs") || path_readable(base + "/tasks")) {
        p.procs = base + "/cgroup.procs";
        p.tasks = base + "/tasks";
        break;
      }
    }
  }
  g_fg_paths = p;
  g_fg_cpuset_ok = (!p.procs.empty() && path_readable(p.procs)) ||
                   (!p.tasks.empty() && path_readable(p.tasks));
  if (!g_fg_cpuset_ok) {
    powerd::Logger::instance().log_throttled(
        powerd::LogLevel::kWarn, "fg_cpuset_missing", 300000,
        "cpuset 路径不可用（" + p.procs + " / " + p.tasks +
            "）：前台检测回落到推送/last_good；特殊 ROM 可设 FG_CPUSET_DIR 或 FG_BACKEND=dumpsys");
  }
}

static void configure_foreground_watcher(const powerd::ConfigLoader& cfg) {
  std::set<std::string> ignore = powerd::parse_pkg_set(cfg.get_str("FG_IGNORE_PKGS", ""));
  ignore.insert("android");
  ignore.insert("com.android.systemui");
  ignore.insert("com.oplus.games");
  g_fg_watcher.set_ignore(ignore);
  g_fg_ignore_pkgs = ignore;
  g_fg_push_ttl_ms = std::max(1000L, cfg.get_long("FG_PUSH_TTL_MS", 6000));

  std::set<std::string> ime = powerd::default_ime_packages();
  for (const auto& p : powerd::parse_pkg_set(cfg.get_str("FG_IME_PKGS", ""))) ime.insert(p);
  g_fg_watcher.set_ime(ime);
  g_fg_watcher.set_area_pct(static_cast<int>(cfg.get_long("FG_MIN_AREA_PCT", 35)));
  g_fg_watcher.set_landscape_pct(static_cast<int>(cfg.get_long("FG_LANDSCAPE_MIN_PCT", 50)));
  configure_cpuset_paths(cfg);
}

// 上一次 dumpsys window 成功解析的时刻（steady ms）：给「可见游戏窗口」兜底复用同一份结果
static long g_fg_dump_ok_ms = 0;
// 连续失败次数：dumpsys 在某些 ROM 上会持续超时/报错，失败后指数退避，别每轮 fork
static int g_fg_fail_streak = 0;

// 返回前台包名；拿不到（dumpsys 失败/没有候选）时返回空，由调用方沿用上次结果
static std::string detect_foreground_full() {
  if (!g_fg_watcher.refresh()) return "";
  g_fg_dump_ok_ms = now_ms();
  return g_fg_watcher.result().package;
}

// ── 前台检测 v2（对齐 Kin v1.1b / 261129）────────────────────────────────
// 优先级：① 推送 run/app_state（App 上报，TTL=g_fg_push_ttl_ms）
//         → ② top-app cpuset 快路径（零 fork，FG_CPUSET_TTL_MS 缓存）
//         → ③ last_good + 进程存活（扫 /proc）
//         → ④ dumpsys 窗口栈（仅 FG_BACKEND=dumpsys 显式开启）
// dumpsys 在游戏全屏时会让 WindowManager binder 进 D 态，timeout 打不断、
// pclose 回收不了，旧实现每 1~2 秒 fork 一次，正是 Kin 判死的那个坑。
static powerd::TopAppCache g_fg_cpuset;
static powerd::PresenceCache g_fg_presence;
static std::string g_fg_last_good;
static long g_fg_last_good_ms = 0;
static std::string g_fg_src = "none";

static bool fg_dumpsys_enabled(const powerd::ConfigLoader& cfg) {
  return cfg.get_str("FG_BACKEND", "auto") == "dumpsys" ||
         cfg.get_bool("FG_DUMPSYS", false);
}

static std::string detect_foreground_v2(const powerd::ConfigLoader& cfg, long now,
                                        long probe_interval_ms,
                                        const std::set<std::string>& games) {
  // ① Kin 无障碍推送 = 最高优先级；不做 cpuset 二次校验。
  // 这正是 Kin 修复小窗/分屏误判的关键：top-app 可能变成小窗包，但推送仍是主应用。
  const long push_ttl = std::max(1000L, cfg.get_long("FG_PUSH_TTL_MS", 6000));
  const std::string pushed = read_kin_pushed(push_ttl);
  if (!pushed.empty()) {
    if (!kin_blacklisted_pkg(pushed, g_fg_ignore_pkgs)) {
      g_fg_last_good = pushed;
      g_fg_last_good_ms = now;
      g_fg_src = "kin_accessibility";
      return pushed;
    }
    // Kin 规则：推送是桌面/输入法时不直接捞任意 top-app；只允许一个已知游戏
    // 被 cpuset 证实仍在 top-app，防止输入法/桌面成为游戏前台，也防止后台残留误启。
    std::string pkg;
    bool ambiguous = false;
    g_fg_cpuset.get(g_fg_paths, g_fg_ignore_pkgs, now,
                    std::max(0L, cfg.get_long("FG_CPUSET_TTL_MS", 300)), &pkg,
                    nullptr, &ambiguous, {});
    if (!ambiguous && !pkg.empty() && games.count(pkg) != 0) {
      g_fg_last_good = pkg;
      g_fg_last_good_ms = now;
      g_fg_src = "kin_blacklist_cpuset_game";
      return pkg;
    }
    g_fg_src = "kin_accessibility_blacklist";
    return {};
  }

  // ② 无障碍推送不可用时，严格对齐 Kin getTopAppFast：cpuset 快路径，空结果也缓存。
  // Kin 在这里把黑名单包名也照原样返回（只换 src），由上层判断"桌面/idle"；
  // 直接返回空会让上层分不清「真的没前台」和「前台是输入法」，也会让日志看不到真相。
  const long ttl = std::max(0L, cfg.get_long("FG_CPUSET_TTL_MS", 300));
  std::string pkg;
  bool ambiguous = false;
  if (g_fg_cpuset.get(g_fg_paths, g_fg_ignore_pkgs, now, ttl, &pkg, nullptr, &ambiguous, {})) {
    if (kin_blacklisted_pkg(pkg, g_fg_ignore_pkgs)) {
      g_fg_src = "kin_top_app_cpuset_blacklist";
      return pkg;
    }
    g_fg_last_good = pkg;
    g_fg_last_good_ms = now;
    g_fg_src = "kin_top_app_cpuset";
    return pkg;
  }

  // ③ Kin last_good_alive：只有上一轮的非黑名单包仍在 /proc 才沿用。
  const long sec = std::max(0L, cfg.get_long("FG_LASTGOOD_SEC", 2));
  if (sec > 0 && !g_fg_last_good.empty()) {
    const long window = std::max(sec * 1000, probe_interval_ms + 500);
    if (now - g_fg_last_good_ms <= window &&
        g_fg_presence.alive(g_fg_last_good, g_fg_paths.proc_root, now, 2000)) {
      g_fg_src = "kin_last_good_alive";
      return g_fg_last_good;
    }
  }

  // ④ dumpsys 只保留显式逃生门，不进入默认 Kin 热路径。
  if (fg_dumpsys_enabled(cfg)) {
    const std::string fg = detect_foreground_full();
    if (!fg.empty()) {
      g_fg_last_good = fg;
      g_fg_last_good_ms = now;
      g_fg_src = "dumpsys_escape";
    }
    return fg;
  }
  g_fg_src = ambiguous ? "kin_ambiguous" : "kin_unknown";
  return {};
}

// ── CPU 温度（AUX_TEMP_C 用）─────────────────────────────────────────────
// 取所有 CPU/GPU 相关热区里的最高值：单点温度在大小核之间差异很大，
// 取最高才不会「大核已经烫了但读到小核凉」而漏降档。单位统一换算成 ℃。
//
// 热区名/数量在运行期基本不变，把「相关热区的 temp 路径」缓存起来，
// 每轮只读 temp 本身，不再 opendir + 逐个读 type（几十个文件）。
static std::vector<std::string> g_temp_zone_paths;
static long g_temp_zone_scan_ms = 0;

static void scan_temp_zones() {
  g_temp_zone_paths.clear();
  DIR* d = opendir("/sys/class/thermal");
  if (!d) return;
  struct dirent* e;
  while ((e = readdir(d)) != nullptr) {
    const std::string name = e->d_name;
    if (name.rfind("thermal_zone", 0) != 0) continue;
    const std::string base = std::string("/sys/class/thermal/") + name;
    const std::string type = powerd::read_text_file(base + "/type", "");
    // trip 点是**阈值配置**不是温度：OnePlus/OPPO 的 cpu-hw-trip-0/1 固定报 95000（95℃），
    // 当成实测温度会让「CPU 95℃」永远成立 —— 甜点自学习会一路把上限压到最低。
    if (type.find("trip") != std::string::npos ||
        type.find("limit") != std::string::npos ||
        type.find("cooling") != std::string::npos ||
        type.find("target") != std::string::npos ||
        type.find("stage") != std::string::npos) {
      continue;
    }
    // 只认 CPU/GPU/SoC 这几类；其他（电池、充电、外壳）不参与降档判断
    const bool relevant = type.find("cpu") != std::string::npos ||
                          type.find("cpullc") != std::string::npos ||
                          type.find("gpuss") != std::string::npos ||
                          type.find("gpu") != std::string::npos ||
                          type.find("soc") != std::string::npos ||
                          type.find("apcc") != std::string::npos;
    if (!relevant) continue;
    g_temp_zone_paths.push_back(base + "/temp");
  }
  closedir(d);
}

static int read_cpu_temp_c() {
  const long now = now_ms();
  if (now - g_temp_zone_scan_ms > 60000) {   // 60s 重扫一次，兼容热区动态出现
    g_temp_zone_scan_ms = now;
    scan_temp_zones();
  }
  int max_c = 0;
  for (const auto& path : g_temp_zone_paths) {
    const long raw = powerd::read_long_file(path, 0);
    if (raw <= 0) continue;
    // 大部分平台是 0.001℃，个别是整数℃
    const int c = raw > 1000 ? static_cast<int>(raw / 1000) : static_cast<int>(raw);
    if (c > max_c) max_c = c;
  }
  return max_c;
}

// ── 电池温度（智能监控展示用，不参与降档决策）─────────────────────────
// 内核上报单位是 0.1℃（如 330 = 33.0℃），个别平台直接给整数℃。
static int read_batt_temp_c() {
  // 电池温度只用于状态展示，5 秒更新一次足够（变化是几十秒级）
  static int cached = 0;
  static long cached_ms = 0;
  const long now = now_ms();
  if (cached_ms > 0 && now - cached_ms < 5000) return cached;
  cached_ms = now;
  for (const char* p : {"/sys/class/power_supply/battery/temp",
                        "/sys/class/power_supply/bms/temp",
                        "/sys/class/power_supply/battery/batt_temp"}) {
    const long raw = powerd::read_long_file(p, 0);
    if (raw == 0) continue;
    const int c = (raw > 100 && raw < 1000) ? static_cast<int>(raw / 10) : static_cast<int>(raw);
    if (c > 0) { cached = c; return c; }
  }
  return cached;
}

// ── 巡检：读 scaling_max_freq 的真实值 ────────────────────────────────────
// 之前 planner 用的是 p.current_max（只在「自己写成功后」更新），厂商 perfd/fpsgo
// 把节点抬回去后我们永远发现不了，限频被静默架空。这里每轮重读一次真实值，
// 让 write_max_freq 的 `cur == v` 跳过只在「确实是我们要的值」时才生效。
static long p_current_max_live(const std::vector<powerd::CpuPolicy>& policies,
                               const std::string& name, const std::string& root) {
  const std::string path = root + "/" + name + "/scaling_max_freq";
  const long cur = powerd::read_long_file(path, 0);
  if (cur > 0) return cur;
  for (const auto& p : policies) {
    if (p.name == name) return p.current_max;   // 节点不可读（权限/容器）时退回缓存
  }
  return 0;
}

// ── 游戏态兜底判定（小窗 / 分屏 / 画中画 / 后台存活）─────────────────────
// detect_foreground_pkg() 只能拿到「焦点窗口」一个包名：开一个别的应用的小窗，
// mCurrentFocus 立刻变成那个小窗，游戏明明还在屏幕上却被判成「已离开游戏」，
// 宽限期（GAME_EXIT_GRACE_SEC）一到就恢复限频 —— 这就是「开小窗就掉帧」的根因。
// 下面补两个更稳的判据：
//   1) 可见窗口里有游戏包（游戏被小窗盖住、分屏、画中画时窗口仍然 isVisible=true）
//   2) 游戏进程还在（后台跑），但排除已 cached 的残留进程，避免退出后一直不解锁
static std::string detect_visible_game_pkg(const std::set<std::string>& games) {
  if (games.empty()) return "";
  // 复用本轮 dumpsys 的解析结果：detect_foreground_full() 刚跑过的话，
  // 窗口列表就在 g_fg_watcher 里，没必要再 fork 一次（一趟几百 ms）。
  if (g_fg_dump_ok_ms > 0 && now_ms() - g_fg_dump_ok_ms < 1500) {
    for (const auto& w : g_fg_watcher.windows()) {
      if (!w.visible || w.pkg.empty()) continue;
      if (games.count(w.pkg) != 0) return w.pkg;
    }
    return "";
  }
  FILE* p = powerd::shell_popen("/system/bin/timeout 4 /system/bin/dumpsys window windows 2>/dev/null");
  if (!p) return "";
  std::string cur, hit;
  char buf[512];
  while (fgets(buf, sizeof(buf), p)) {
    std::string l(buf);
    // 每个窗口块以 "Window #" 开头；块内 package= 给出包名，isVisible=true 表示真正可见
    if (l.find("Window #") != std::string::npos) { cur.clear(); continue; }
    const size_t pos = l.find("package=");
    if (pos != std::string::npos) {
      size_t b = pos + 8, e = b;
      while (e < l.size() && !std::isspace(static_cast<unsigned char>(l[e]))) ++e;
      cur = l.substr(b, e - b);
      continue;
    }
    if (!cur.empty() && l.find("isVisible=true") != std::string::npos) {
      if (games.count(cur)) { hit = cur; break; }   // 命中即返回，不必读完
      cur.clear();
    }
  }
  powerd::shell_pclose(p);
  return hit;
}

// 读 /proc 找还活着的游戏进程；oom_score_adj >= 900 视为已 cached（退到后台的残留）
static std::string detect_bg_game_pkg(const std::set<std::string>& games,
                                      const std::set<std::string>& ignore, int oom_max) {
  if (games.empty()) return "";
  DIR* d = opendir("/proc");
  if (!d) return "";
  std::string hit;
  struct dirent* e;
  while (hit.empty() && (e = readdir(d)) != nullptr) {
    const char* n = e->d_name;
    if (n[0] < '1' || n[0] > '9') continue;
    const std::string base = std::string("/proc/") + n;
    // cmdline 首段就是进程名（Android 上 app 进程名 = 包名，可能带 :子进程后缀）
    std::ifstream cf(base + "/cmdline", std::ios::binary);
    if (!cf) continue;
    std::string cmd;
    std::getline(cf, cmd, '\0');
    if (cmd.empty()) continue;
    const size_t slash = cmd.find_last_of('/');
    std::string name = slash == std::string::npos ? cmd : cmd.substr(slash + 1);
    const size_t colon = name.find(':');
    if (colon != std::string::npos) name = name.substr(0, colon);
    if (name.empty() || !games.count(name) || ignore.count(name)) continue;
    std::ifstream af(base + "/oom_score_adj");
    int adj = 0;
    if (!(af >> adj)) continue;
    // 默认 900：Android 的 cached 档从 900 起（进程已被冻结、可随时回收），
    // 到达即视为「游戏已退出」。想更严格可设 800/700；设 1000 则连 cached 也算。
    if (adj >= oom_max) continue;
    // 子进程（com.xxx:unity / :remote 之类）单独宽松判定会出大问题：
    // 游戏退到后台后主进程被回收、子进程却常常残留，adj 还可能是 0~100，
    // 于是「游戏态永远退不出去」，CPU/GPU 一直停在解锁后的最高频。
    // 所以子进程只认「可感知及以上」（adj <= 100）这一档。
    if (colon != std::string::npos && adj > 100) continue;
    hit = name;
  }
  closedir(d);
  return hit;
}

// ── 游戏态节点权限放权（参考 v1.2.5）──────────────────────────────────────
// 进游戏把 CPU/GPU/调速器节点的写权限交给厂商调度（perfd / fpsgo / ged 等 uid 各 ROM 不同，
// 所以放 0666），退出或停止时按 journal 逐条还原。老模块实测收紧到 0660 会让系统改不了频率。
struct PermOp {
  std::string path;
  mode_t mode;
  uid_t uid;
  gid_t gid;
};

static bool loosen_node_perm(const std::string& node, std::vector<PermOp>* out) {
  struct stat st {};
  if (::stat(node.c_str(), &st) != 0) return false;
  for (const auto& o : *out) {
    if (o.path == node) return false;   // 已在账本里，不重复记录
  }
  out->push_back(PermOp{node, static_cast<mode_t>(st.st_mode & 07777), st.st_uid, st.st_gid});
  ::chmod(node.c_str(), 0666);
  return true;
}

static void save_perm_journal(const std::string& file, const std::vector<PermOp>& ops) {
  std::ofstream f(file, std::ios::trunc);
  if (!f) return;
  for (const auto& o : ops) {
    f << o.path << " " << std::oct << o.mode << std::dec << " " << o.uid << ":" << o.gid << "\n";
  }
}

static bool restore_perm_journal(const std::string& file) {
  std::ifstream f(file);
  if (!f) return true;
  int ok = 0, fail = 0;
  std::string line;
  while (std::getline(f, line)) {
    std::istringstream iss(line);
    std::string path, mode_s, ug;
    if (!(iss >> path >> mode_s >> ug)) continue;
    const mode_t mode = static_cast<mode_t>(std::strtol(mode_s.c_str(), nullptr, 8));
    const auto colon = ug.find(':');
    if (colon != std::string::npos) {
      const uid_t u = static_cast<uid_t>(std::atoi(ug.substr(0, colon).c_str()));
      const gid_t g = static_cast<gid_t>(std::atoi(ug.substr(colon + 1).c_str()));
      if (::chown(path.c_str(), u, g) != 0) {
        powerd::Logger::instance().debug("恢复节点属主失败 " + path);
      }
    }
    if (::chmod(path.c_str(), mode) == 0) ++ok;
    else ++fail;
  }
  f.close();
  if (fail == 0) {
    ::unlink(file.c_str());
  } else {
    powerd::Logger::instance().log_throttled(
        powerd::LogLevel::kWarn, "perm_journal_keep", 300000,
        "节点权限账本有 " + std::to_string(fail) + " 项恢复失败，保留待下次重试");
  }
  if (ok > 0) powerd::Logger::instance().info("游戏放权已收回（恢复 " + std::to_string(ok) + " 个节点权限）");
  return fail == 0;
}


// ── GPU 原值账本：崩溃 / 升级强杀后按它还原 max/min/pwrlevel ──────────────
// 格式（TAB 分隔）：<kind>\t<path>\t<raw_value>，kind = max|min|pwrlevel
// 与 CPU 的 powerd.conf.originals 同思路：没有账本就只能拿「当前值」猜原值，
// 而当前值可能已被自己压过，会形成越用越低的 ratchet。
static void save_gpu_journal(const std::string& file, const std::string& max_path,
                             long max_raw, const std::string& min_path, long min_raw,
                             const std::string& pwr_path, long pwr_level) {
  if (file.empty()) return;
  std::ofstream f(file, std::ios::trunc);
  if (!f) return;
  if (!pwr_path.empty() && pwr_level >= 0) {
    f << "pwrlevel\t" << pwr_path << '\t' << pwr_level << '\n';
  }
  if (!min_path.empty() && min_raw > 0) f << "min\t" << min_path << '\t' << min_raw << '\n';
  if (!max_path.empty() && max_raw > 0) f << "max\t" << max_path << '\t' << max_raw << '\n';
}

static bool restore_gpu_journal(const std::string& file) {
  std::ifstream f(file);
  if (!f) return true;
  std::string max_p, min_p, pwr_p;
  long max_v = 0, min_v = 0, pwr_v = -1;
  std::string line;
  while (std::getline(f, line)) {
    const size_t t1 = line.find('\t');
    if (t1 == std::string::npos) continue;
    const size_t t2 = line.find('\t', t1 + 1);
    if (t2 == std::string::npos) continue;
    const std::string kind = line.substr(0, t1);
    const std::string path = line.substr(t1 + 1, t2 - t1 - 1);
    const long v = std::atol(line.substr(t2 + 1).c_str());
    if (kind == "max") { max_p = path; max_v = v; }
    else if (kind == "min") { min_p = path; min_v = v; }
    else if (kind == "pwrlevel") { pwr_p = path; pwr_v = v; }
  }
  f.close();
  int n = 0, fail = 0;
  auto wr = [&](const std::string& p, long v) {
    if (p.empty() || v < 0) return;
    if (write_sysfs_node(p, std::to_string(v), nullptr)) ++n;
    else ++fail;
  };
  if (pwr_v >= 0) wr(pwr_p, pwr_v);   // 先放开档位，后面写频率才不会被 clamp
  if (max_v > 0 && !min_p.empty()) {
    const long cur_min = powerd::read_long_file(min_p, 0);
    if (cur_min > 0 && cur_min > max_v) wr(min_p, max_v);   // min>max 会被内核拒绝
  }
  if (max_v > 0) wr(max_p, max_v);
  if (min_v > 0) wr(min_p, min_v);
  if (fail == 0) {
    ::unlink(file.c_str());
  } else {
    // 节点不存在 / 只读 / 驱动未就绪：账本必须留到下次重试，删了就永久丢失恢复依据
    powerd::Logger::instance().log_throttled(
        powerd::LogLevel::kWarn, "gpu_journal_keep", 300000,
        "GPU 账本有 " + std::to_string(fail) + " 项恢复失败，保留待下次重试");
  }
  if (n > 0) powerd::Logger::instance().warn("按 GPU 账本还原 " + std::to_string(n) + " 个节点");
  return fail == 0;
}

// ── 通用「路径 + 值」账本（调速器参数）：TAB 分隔，值可含空格 ──────────────
static void save_kv_journal(const std::string& file,
                            const std::vector<std::pair<std::string, std::string>>& kv) {
  if (file.empty()) return;
  std::ofstream f(file, std::ios::trunc);
  if (!f) return;
  for (const auto& p : kv) {
    if (p.first.empty() || p.second.empty()) continue;
    f << p.first << '\t' << p.second << '\n';
  }
}

static bool restore_kv_journal(const std::string& file, const char* tag) {
  std::ifstream f(file);
  if (!f) return true;
  std::string line;
  int n = 0, fail = 0;
  while (std::getline(f, line)) {
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) continue;
    const std::string path = line.substr(0, tab);
    const std::string val = line.substr(tab + 1);
    if (path.empty() || val.empty()) continue;
    if (write_sysfs_node(path, val, nullptr)) ++n;
    else ++fail;
  }
  f.close();
  if (fail == 0) {
    ::unlink(file.c_str());
  } else {
    powerd::Logger::instance().log_throttled(
        powerd::LogLevel::kWarn, std::string("kv_journal_keep_") + tag, 300000,
        std::string("账本") + tag + "有 " + std::to_string(fail) + " 项恢复失败，保留待下次重试");
  }
  if (n > 0) {
    powerd::Logger::instance().warn(std::string("按账本还原") + tag + " " +
                                    std::to_string(n) + " 项");
  }
  return fail == 0;
}

// 平台默认调速器：骁龙 = walt，天玑 = sug / sugov；用该 policy 的可用列表校验后再写
static std::string platform_default_gov(const std::string& base_path) {
  static int is_mtk = -1;
  if (is_mtk < 0) {
    auto prop = [](const char* k) {
      std::string out;
      std::string cmd = std::string("/system/bin/getprop ") + k;
      FILE* f = powerd::shell_popen(cmd.c_str());
      if (f) {
        char buf[128];
        if (fgets(buf, sizeof(buf), f)) out = buf;
        powerd::shell_pclose(f);
      }
      while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
      return out;
    };
    std::string plat = prop("ro.board.platform") + " " + prop("ro.soc.model") + " " + prop("ro.hardware");
    std::string low;
    for (char c : plat) low += static_cast<char>(std::tolower(c));
    is_mtk = (low.find("mt") != std::string::npos || low.find("mediatek") != std::string::npos ||
              low.find("dimensity") != std::string::npos) ? 1 : 0;
  }
  const std::string avail = powerd::read_text_file(base_path + "/scaling_available_governors", "");
  auto has = [&](const char* g) {
    return avail.empty() || avail.find(std::string(" ") + g + " ") != std::string::npos ||
           avail.find(std::string(" ") + g) == 0 || avail.find(std::string(g) + " ") == 0 ||
           avail == std::string(g);
  };
  const char* m_cands[] = {"sugov", "sugov_ext", "schedutil"};
  const char* q_cands[] = {"walt", "schedutil", "conservative"};
  if (is_mtk == 1) {
    for (const char* g : m_cands) if (has(g)) return g;
  } else {
    for (const char* g : q_cands) if (has(g)) return g;
  }
  return "";
}

// 日用封顶计划 -> policy 表（启动与 SIGHUP 共用，避免两处各算一遍）
static void fill_daily_map(const std::vector<powerd::PolicyPlan>& daily,
                           std::map<std::string, long>* out, std::string* desc) {
  if (!out) return;
  out->clear();
  if (desc) desc->clear();
  for (const auto& d : daily) {
    if (d.daily_cap <= 0) continue;
    (*out)[d.policy] = d.daily_cap;
    if (!desc) continue;
    if (!desc->empty()) *desc += ", ";
    *desc += d.policy + "=" + std::to_string(d.daily_cap / 1000) + "MHz(" +
             std::to_string(d.hardware_max > 0 ? d.daily_cap * 100 / d.hardware_max : 0) + "%)";
  }
}

// SoC 基线的 soft_limit 是"红线"：和百分比封顶取更小者；游戏态不受它约束
// 把 profile 应用到日用封顶（daily_map，kHz；0 = 未设置）。
// 两种写法都认：
//   1) [policy.policyX] soft_limit = 绝对频率（老的按名写法）
//   2) [cluster.N] / [cluster.little|mid|prime] soft_limit_pct = 该簇 hw max 的百分比
// 第 2 种与机型无关：簇排名按 hardware_max 升序，换 SoC 不用改数字。
static void apply_soc_soft_limit(const powerd::SocProfile& prof,
                                 const std::vector<powerd::CpuPolicy>& policies,
                                 std::map<std::string, long>* out) {
  if (!out || !prof.loaded) return;
  std::vector<const powerd::CpuPolicy*> order;
  for (const auto& p : policies) {
    if (p.hardware_max > 0) order.push_back(&p);
  }
  std::sort(order.begin(), order.end(),
            [](const powerd::CpuPolicy* a, const powerd::CpuPolicy* b) {
              return a->hardware_max < b->hardware_max;
            });
  const int total = static_cast<int>(order.size());
  for (int i = 0; i < total; ++i) {
    const powerd::CpuPolicy& p = *order[i];
    long lim = 0;
    const auto di = out->find(p.name);
    if (di != out->end()) lim = di->second;   // 已有日用封顶
    // 1) 绝对 soft_limit
    if (const powerd::PolicyProfile* pp = prof.policy(p.name); pp && pp->soft_limit > 0) {
      if (lim == 0 || pp->soft_limit < lim) lim = pp->soft_limit;
    }
    // 2) 按簇角色的百分比
    if (const powerd::ClusterBand* band = powerd::band_for(prof, i, total);
        band != nullptr && band->soft_limit_pct > 0) {
      const int pct = std::max(1, std::min(100, band->soft_limit_pct));
      const long v = p.hardware_max * pct / 100;
      if (v > 0 && (lim == 0 || v < lim)) lim = v;
    }
    if (lim <= 0) continue;
    const long before = (di != out->end()) ? di->second : 0;
    if (before != lim) {
      powerd::Logger::instance().info("SoC 基线压制 " + p.name + "：" +
                                      std::to_string((before > 0 ? before : p.hardware_max) / 1000) +
                                      "MHz -> " + std::to_string(lim / 1000) + "MHz");
    }
    (*out)[p.name] = lim;
  }
}

namespace {
bool is_kin_module_active() {
  const char* env = std::getenv("POWERD_KIN_MODULE_DIR");
  const std::string dir = (env && *env) ? std::string(env) : std::string("/data/adb/modules/Kin");
  struct stat st {};
  if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
  if (::access((dir + "/disable").c_str(), F_OK) == 0) return false;
  if (::access((dir + "/remove").c_str(), F_OK) == 0) return false;
  return true;
}
}  // namespace

int main(int argc, char** argv) {
  using namespace powerd;

  std::string config_path;
  std::string games_arg;
  std::vector<std::string> overrides;
  bool dry_run_flag = false;
  bool once = false;
  bool daemon_mode = false, stop_cmd = false, restart_cmd = false, status_cmd = false, probe_cmd = false;
  std::string log_level_override;
  int ready_fd = -1;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--config" && i + 1 < argc) {
      config_path = argv[++i];
    } else if (a == "--games" && i + 1 < argc) {
      games_arg = argv[++i];
    } else if (a == "start") {
      daemon_mode = true;
    } else if (a == "stop") {
      stop_cmd = true;
    } else if (a == "restart") {
      restart_cmd = true; daemon_mode = true;
    } else if (a == "status") {
      status_cmd = true;
    } else if (a == "probe") {
      probe_cmd = true;
    } else if (a == "--daemon") {
      daemon_mode = true;
    } else if (a == "--stop") {
      stop_cmd = true;
    } else if (a == "--restart") {
      restart_cmd = true; daemon_mode = true;
    } else if (a == "--status") {
      status_cmd = true;
    } else if (a == "--probe") {
      probe_cmd = true;
    } else if (a == "--dry-run") {
      dry_run_flag = true;
    } else if (a == "--set" && i + 1 < argc) {
      overrides.push_back(argv[++i]);
    } else if (a == "--once") {
      once = true;
    } else if (a == "--log-level" && i + 1 < argc) {
      log_level_override = argv[++i];
    } else if (a == "-h" || a == "--help") {
      print_usage();
      return 0;
    } else {
      // 支持 KEY=VALUE 形式的直接覆盖
      if (a.find('=') != std::string::npos) {
        overrides.push_back(a);
      } else {
        std::cerr << "未知参数: " << a << "\n";
        print_usage();
        return 2;
      }
    }
  }

  // 生命周期命令只需要路径，不应初始化控制器或扫描 sysfs。
  std::string module_dir;
  if (!config_path.empty()) {
    const size_t slash = config_path.find_last_of("/");
    if (slash != std::string::npos) module_dir = config_path.substr(0, slash);
  }
  // 没给 --config 时按可执行文件位置推断模块目录（<module>/bin/powerd），
  // 否则 cwd 是 / 时锁目录建不出来，启动会报 "lock unavailable"。
  if (module_dir.empty()) {
    char exe[PATH_MAX];
    ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
      exe[n] = '\0';
      std::string p(exe);
      const size_t b1 = p.find_last_of('/');            // .../bin/powerd
      if (b1 != std::string::npos) {
        const size_t b2 = p.find_last_of('/', b1 - 1);  // .../bin
        if (b2 != std::string::npos) {
          const size_t b3 = p.find_last_of('/', b2 - 1);// .../<module>
          if (b3 != std::string::npos) module_dir = p.substr(0, b3);
          else module_dir = p.substr(0, b2);
        }
      }
    }
  }
  if (module_dir.empty()) module_dir = ".";
  if (config_path.empty()) config_path = module_dir + "/powerd.conf";
  DaemonManager daemon(module_dir, config_path);
  if (stop_cmd || restart_cmd) {
    const int n = daemon.stop_running();
    std::cout << "stopped=" << n << "\n";
    if (stop_cmd) return 0;
  }
  if (status_cmd || probe_cmd) {
    const bool alive = daemon.locked_alive();
    if (status_cmd) {
      const DaemonState st = daemon.read_published();
      std::cout << "alive=" << (alive ? 1 : 0) << "\n"
                << "state=" << st.state << "\n"
                << "game_proc=" << st.game_proc << "\n"
                << "game_pkg=" << st.game_pkg << "\n"
                << "game_pid=" << st.game_pid << "\n"
                << "last_seen=" << st.last_seen << "\n"
                << "gpu_result=" << st.gpu_result << "\n"
                << "screen=" << st.screen << "\n"
                << "scene=" << st.scene << "\n"
                << "soc=" << st.soc << "\n";
    }
    return alive ? 0 : (probe_cmd ? 1 : 0);
  }
  if (daemon_mode) {
    // 除非显式要求前台运行，否则先脱离调用方的会话
    const char* nofork = getenv("POWERD_NO_FORK");
    if (!(nofork && std::string(nofork) == "1")) {
      std::string log_path;
      {
        // 尽量复用配置里的 LOG_FILE，读不到就用模块目录下的 powerd.log
        std::ifstream probe(config_path.empty() ? (module_dir + "/powerd.conf").c_str() : config_path.c_str());
        std::string line;
        while (std::getline(probe, line)) {
          const size_t eq = line.find('=');
          if (eq == std::string::npos) continue;
          std::string k = line.substr(0, eq);
          while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
          if (k != "LOG_FILE") continue;
          std::string v = line.substr(eq + 1);
          while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
          while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
          if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
          if (!v.empty() && v[0] == '/') log_path = v;
          break;
        }
      }
      if (!daemonize(module_dir, log_path, &ready_fd)) {
        std::cerr << "powerd: daemonize failed\n";
        return 1;
      }
    }
    if (!daemon.acquire_lock()) {
      const long owner = daemon.read_locked_pid();
      std::cerr << "powerd: daemon already running or lock unavailable";
      if (owner > 0) {
        // 把占用者的命令行打出来：一眼区分是"老 shell 守护"还是"另一个 powerd"
        std::string cmd;
        std::ifstream cf("/proc/" + std::to_string(owner) + "/cmdline");
        std::string part;
        while (std::getline(cf, part, '\0')) {
          if (!cmd.empty()) cmd += ' ';
          cmd += part;
        }
        if (cmd.empty()) cmd = "(cmdline 读取失败)";
        std::cerr << "  [pid " << owner << " " << cmd << "]";
        std::cerr << "\n提示：若是 powerd.sh 老版本在跑，执行 powerd.sh stop 或重刷本模块";
      }
      std::cerr << "\n";
      daemon_notify(ready_fd, "ERR lock unavailable or daemon already running");
      return 1;
    }
  }

  // ---- 配置加载 ----
  ConfigLoader cfg;
  cfg.load_defaults();
  if (!config_path.empty()) {
    std::string err;
    if (!cfg.load_file(config_path, &err)) {
      Logger::instance().warn(err);
    }
  }
  for (const auto& kv : overrides) {
    std::string err;
    if (!cfg.apply_override(kv, &err)) {
      Logger::instance().warn("忽略无效覆盖: " + (err.empty() ? kv : err));
    }
  }

  std::string lv = log_level_override.empty() ? cfg.get_str("POWERD_LOG_LEVEL", "info") : log_level_override;
  if (lv == "debug") Logger::instance().set_level(LogLevel::kDebug);
  else if (lv == "warn") Logger::instance().set_level(LogLevel::kWarn);
  else if (lv == "error") Logger::instance().set_level(LogLevel::kError);
  else Logger::instance().set_level(LogLevel::kInfo);

  bool dry_run = dry_run_flag || cfg.get_bool("POWERD_DRY_RUN", false);

  // LIMIT_MODE=off：只监控不写设备。
  // 旧版这个键在引擎里没有任何语义（只有 shell 层看它决定要不要拉起守护），
  // 手改 conf 成 off 后重启守护仍会照常限频，用户看到的是"关不掉"。
  // dry_run 在启动时被固化进执行器/GPU 控制器，运行中无法安全翻转：
  // SIGHUP 检测到 off 状态变化时干净退出，由看门狗按新配置重新拉起（见重载段）。
  const bool limit_off_at_start = cfg.get_str("LIMIT_MODE", "basic") == "off";
  if (limit_off_at_start && !dry_run) {
    dry_run = true;
    Logger::instance().warn("LIMIT_MODE=off：本次运行只监控，不写任何 sysfs");
  }

  // 模块目录（配置文件所在目录）：profiles/、run/、账本都在它下面
  const std::string mod_dir = [&]() {
    const auto pos = config_path.find_last_of('/');
    return pos == std::string::npos ? std::string(".") : config_path.substr(0, pos);
  }();

  // 与 Kin 互斥：启动前检测，避免两边争写 CPU/GPU 频率（在任何 sysfs / 原值账本之前）
  if (is_kin_module_active()) {
    Logger::instance().error("检测到已启用的 Kin 调度模块，为避免频率争写拒绝启动；请禁用或卸载 Kin");
    if (daemon_mode) {
      DaemonState st;
      st.state = "conflict";
      daemon.publish(st);
      daemon.release_lock();
    }
    daemon_notify(ready_fd, "ERR Kin module conflict");
    return 1;
  }

  // run/ 目录：app_fg / status / *_min.saved / gov.saved 都写这里。
  // 模块包自带这个目录，但手工跑或换目录时缺了会让这些文件静默写失败。
  {
    const std::string run_dir = mod_dir + "/run";
    ::mkdir(run_dir.c_str(), 0755);
    // run/cmd 与 run/app_state 预建空文件：inotify 的文件级 watch 只有文件存在才挂得上，
    // 否则「第一次写命令/第一次上报」要等到下一轮 rearm 才发现（多等一个采样周期）。
    for (const char* n : {"cmd", "app_state"}) {
      const std::string p = run_dir + "/" + n;
      const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT, 0644);
      if (fd >= 0) ::close(fd);
    }
  }

  // 上次异常退出留下的 GPU / 调速器参数账本：先还原再重新探测原值。
  // 不还原就直接读节点，会把上次的限频值当成「原值」记下来（ratchet）。
  const bool gpu_journal_ok = restore_gpu_journal(mod_dir + "/run/gpu.saved");
  const bool gov_param_journal_ok =
      restore_kv_journal(mod_dir + "/run/gov_param.saved", "调速器参数");
  const bool gov_tune_journal_ok =
      restore_kv_journal(mod_dir + "/run/gov_tune.saved", "GOV_P_* 参数");

  // 日志文件：用于体积控制（超过 1MB 自动裁剪到最近 256KB）
  {
    std::string lp = cfg.get_str("LOG_FILE", "");
    if (lp.empty()) lp = module_dir.empty() ? "" : (module_dir + "/powerd.log");
    if (!lp.empty()) {
      Logger::instance().set_log_path(lp);
      Logger::instance().trim_if_needed();
    }
  }

  // ---- 事件唤醒层（inotify）：配置 / 游戏名单 / App 上报 / 命令文件 ----
  // 参考 AZenith：主循环用 poll 等到「下一采样点」或「有意义的文件变化」，
  // 而不是固定分片睡眠 + 全量轮询。
  powerd::Wakeup wakeup;
  {
    if (!config_path.empty()) wakeup.watch_file(config_path, powerd::Wakeup::kConfig);
    std::string gf = powerd::resolve_mod_path(mod_dir, cfg.get_str("GAMES_FILE", "games.txt"));
    wakeup.watch_file(gf, powerd::Wakeup::kGames);
    wakeup.watch_file(mod_dir + "/games.json", powerd::Wakeup::kGames);
    wakeup.watch_file(mod_dir + "/run/app_state", powerd::Wakeup::kAppFg);
    wakeup.watch_file(mod_dir + "/run/cmd", powerd::Wakeup::kCmd);
    if (wakeup.ok()) {
      Logger::instance().info("事件唤醒已启用（inotify）：配置 " +
                              (config_path.empty() ? std::string("(无)") : config_path) +
                              " · 游戏名单 " + gf + " · run/app_state · run/cmd");
    } else {
      Logger::instance().warn("inotify 不可用，回落到周期轮询");
    }
  }

  // ---- games.json：逐游戏覆盖（可选，参考 AZenith gamelist）----
  //   exit_grace_sec / keep_bg / takeover 三个键，见 include/games_json.hpp
  std::map<std::string, powerd::GameOverride> game_overrides;
  auto load_game_overrides = [&]() {
    game_overrides.clear();
    const std::string gj = mod_dir + "/games.json";
    std::ifstream f(gj);
    if (!f) return;
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string err;
    game_overrides = powerd::parse_games_json(text, &err);
    if (!err.empty()) {
      Logger::instance().warn("games.json 解析：" + err + "（已生效 " +
                              std::to_string(game_overrides.size()) + " 条）");
    } else if (!game_overrides.empty()) {
      Logger::instance().info("games.json 逐游戏覆盖：" +
                              std::to_string(game_overrides.size()) + " 条");
    }
  };
  load_game_overrides();

  // ---- 游戏状态机参数 ----
  configure_foreground_watcher(cfg);

  // ---- 基线内核参数（[BASELINE_INIT]）：启动写一次，退出还原 ----
  BaselineOptions baseline_opt;
  baseline_opt.allow_sys = cfg.get_bool("BASELINE_INIT_ALLOW_SYS", false);
  baseline_opt.dry_run = dry_run;
  const bool baseline_enabled = cfg.get_bool("BASELINE_INIT_ENABLE", false);
  const bool baseline_restore_on_exit = cfg.get_bool("BASELINE_INIT_RESTORE", true);
  BaselineResult baseline_applied;
  BaselineResult baseline_written;
  if (baseline_enabled) {
    std::string bfile = cfg.get_str("BASELINE_INIT_FILE", "profiles/baseline_init.conf");
    if (!bfile.empty() && bfile.front() != '/') bfile = mod_dir + "/" + bfile;
    const auto entries = load_baseline_file(bfile);
    if (entries.empty()) {
      Logger::instance().warn("BASELINE_INIT 已启用但没读到条目：" + bfile);
    } else {
      Logger::instance().info("BASELINE_INIT 载入 " + std::to_string(entries.size()) + " 项 from " + bfile);
      baseline_written = apply_baseline(entries, baseline_opt);
    }
  }
  GameTakeover takeover = parse_game_takeover(cfg.get_str("GAME_TAKEOVER", "auto"));
  GameTakeover default_takeover = takeover;   // games.json 覆盖失效后回落
  long exit_grace_ms = cfg.get_long("GAME_EXIT_GRACE_SEC", 3) * 1000;
  long default_exit_grace_ms = exit_grace_ms;   // games.json 覆盖失效后回落
  long no_frame_timeout_ms = cfg.get_long("FAS_NO_FRAME_TIMEOUT_SEC", 10) * 1000;
  if (exit_grace_ms < 0) exit_grace_ms = 0;
  if (no_frame_timeout_ms < 0) no_frame_timeout_ms = 0;

  // 游戏态兜底判定开关（见 detect_visible_game_pkg / detect_bg_game_pkg）
  //  GAME_KEEP_VISIBLE: 屏幕上还有游戏的可见窗口就算游戏态（小窗/分屏/画中画）
  //  GAME_KEEP_BG     : 游戏进程还在后台跑就继续算游戏态（不主动开启，只续命）
  //  GAME_BG_OOM_MAX  : 后台进程 oom_score_adj 上限；>=900 是 Android 的 cached 档，
  //                     即进程已被冻结/回收，按「游戏已退出」处理
  //  GAME_BG_IGNORE   : 后台判定要忽略的包（逗号分隔，默认排除厂商游戏中心）
  bool game_keep_visible = cfg.get_bool("GAME_KEEP_VISIBLE", true);
  bool game_keep_bg = cfg.get_bool("GAME_KEEP_BG", true);
  bool game_keep_bg_cur = game_keep_bg;   // 可被 games.json 临时覆盖
  const int game_bg_oom_max = static_cast<int>(cfg.get_long("GAME_BG_OOM_MAX", 900));
  std::set<std::string> game_bg_ignore;
  {
    const std::string ign = cfg.get_str("GAME_BG_IGNORE", "com.oplus.games");
    std::string cur;
    for (char ch : ign) {
      if (ch == ',' || ch == ' ') {
        if (!cur.empty()) game_bg_ignore.insert(cur);
        cur.clear();
      } else {
        cur += ch;
      }
    }
    if (!cur.empty()) game_bg_ignore.insert(cur);
  }

  // ---- 游戏包列表：--games > GAMES 配置 > GAMES_FILE 配置 ----
  std::vector<std::string> games;
  if (!games_arg.empty()) {
    games = parse_games_csv(games_arg);
  } else if (!cfg.get_str("GAMES", "").empty()) {
    games = parse_games_csv(cfg.get_str("GAMES", ""));
  } else {
    std::string games_file = cfg.get_str("GAMES_FILE", "games.txt");
    if (!games_file.empty()) games = read_games_file(powerd::resolve_mod_path(mod_dir, games_file));
  }
  Logger::instance().info("游戏名单加载成功：" + std::to_string(games.size()) + " 项");

  // 首次启动输出一次开关状态摘要，便于排查“WebUI/APP 显示与实际不一致”
  {
    const bool aux_on = cfg.get_bool("AUX_ENABLED", false);
    const bool scene_on = cfg.get_bool("SCENE_ENABLED", false);
    const bool gov_tune_on = cfg.get_bool("GOV_TUNE_ENABLED", false);
    const bool fas_on = cfg.get_bool("FAS_CONTROL_ENABLED", true);
    std::string limit_mode = cfg.get_str("LIMIT_MODE", "basic");
    // scene / takeover 都是「频率接管」（每簇 min+max 都归引擎）；其它未知值回落 advanced
    if (limit_mode == "takeover") limit_mode = "scene";
    if (limit_mode != "basic" && limit_mode != "advanced" && limit_mode != "off" &&
        limit_mode != "scene") {
      limit_mode = "advanced";
    }
    Logger::instance().info(std::string("限频模式: ") + limit_mode +
                            " · 辅助调速器: " + (aux_on ? "开" : "关") +
                            " · 场景感知: " + (scene_on ? "开" : "关") +
                            " · 内核参数: " + (gov_tune_on ? "开" : "关"));
    Logger::instance().info(std::string("FAS: ") + (fas_on ? "已启用" : "已关闭") +
                            " · 目标 " + cfg.get_str("FAS_TARGET_FPS", "0") + "fps" +
                            " · 档位 " + cfg.get_str("FAS_TARGET_FPS_LEVELS", "") +
                            " · 余量 " + cfg.get_str("FAS_MARGIN_FPS", "0") +
                            "/基准 " + cfg.get_str("FAS_MARGIN_BASE", "0") + "fps" +
                            " · 温控 " + cfg.get_str("FAS_TEMP_C", "0") + "℃" +
                            " · kp " + cfg.get_str("FAS_KP", "0.0003") +
                            " · util " + cfg.get_str("FAS_UTIL_LOW", "0.10") + "/" +
                            cfg.get_str("FAS_UTIL_MID", "0.55") + "/" +
                            cfg.get_str("FAS_UTIL_HIGH", "0.65"));
    Logger::instance().info("游戏接管: " + cfg.get_str("GAME_TAKEOVER", "auto") +
                            " · 日用调速器: " +
                            (cfg.get_str("CPU_GOVERNOR", "").empty()
                               ? std::string("不干预") : cfg.get_str("CPU_GOVERNOR", "")));
  }

  // ---- AUX 参数 ----
  AuxParams ap;
  ap.enabled = cfg.get_bool("AUX_ENABLED", true);
  ap.up = static_cast<int>(cfg.get_long("AUX_UP", 70));
  ap.down = static_cast<int>(cfg.get_long("AUX_DOWN", 40));
  ap.floor_pct = static_cast<int>(cfg.get_long("AUX_FLOOR", 30));
  ap.step_up = static_cast<int>(cfg.get_long("AUX_STEP_UP", 1));
  ap.step_down = static_cast<int>(cfg.get_long("AUX_STEP_DOWN", 1));
  ap.hyst = static_cast<int>(cfg.get_long("AUX_HYST", 10));
  ap.sample_ms = static_cast<int>(cfg.get_long("AUX_SAMPLE_MS", cfg.get_long("AUX_SAMPLE_SEC", 2) * 1000));
  ap.min_dwell_ms = static_cast<int>(cfg.get_long("AUX_MIN_DWELL_SEC", cfg.get_long("AUX_MIN_DWELL", 4))) * 1000;
  // AUX_PRIME_BIAS 是 0..20 的整数（prime 簇升档阈值上浮量），不是布尔。
  // 用 get_bool 解析时出厂值 "5" 会落到 def=false —— 功能静默关闭。
  ap.prime_bias = static_cast<int>(cfg.get_long("AUX_PRIME_BIAS", 5));
  ap.temp_c = static_cast<int>(cfg.get_long("AUX_TEMP_C", 0));
  // P5：动态调频（min/max 联动 + 速率限制）
  ap.dyn_min = cfg.get_bool("AUX_DYN_MIN", false);
  ap.min_ratio = static_cast<int>(cfg.get_long("AUX_MIN_RATIO", 60));
  ap.min_ratio_prime = static_cast<int>(cfg.get_long("AUX_MIN_RATIO_PRIME", 50));
  ap.min_ratio_mid = static_cast<int>(cfg.get_long("AUX_MIN_RATIO_MID", 60));
  ap.min_ratio_little = static_cast<int>(cfg.get_long("AUX_MIN_RATIO_LITTLE", 70));
  ap.ramp_up_mhz = static_cast<int>(cfg.get_long("AUX_RAMP_UP_MHZ", 600));
  ap.ramp_down_mhz = static_cast<int>(cfg.get_long("AUX_RAMP_DOWN_MHZ", 300));
  // 对齐 Scene limiter：负载 -> 封顶百分比（连续映射），默认开
  ap.scene_mode = cfg.get_str("AUX_MODE", "scene") != "step";
  ap.load_low = static_cast<int>(cfg.get_long("AUX_LOAD_LOW", 35));
  ap.load_mid = static_cast<int>(cfg.get_long("AUX_LOAD_MID", 60));
  ap.load_high = static_cast<int>(cfg.get_long("AUX_LOAD_HIGH", 85));
  ap.pct_low = static_cast<int>(cfg.get_long("AUX_PCT_LOW", 45));
  ap.pct_mid = static_cast<int>(cfg.get_long("AUX_PCT_MID", 70));
  ap.pct_high = static_cast<int>(cfg.get_long("AUX_PCT_HIGH", 100));
  ap.min_floor_only = cfg.get_bool("AUX_MIN_FLOOR_ONLY", true);
  ap.gov_guard = cfg.get_bool("AUX_GOV_GUARD", true);
  if (ap.min_dwell_ms < 0) ap.min_dwell_ms = 0;
  if (ap.sample_ms < 100) ap.sample_ms = 100;

  // ---- 信号处理 ----
  struct sigaction sa;
  std::memset(&sa, 0, sizeof(sa));
  sa.sa_handler = on_sigterm;
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  struct sigaction su;
  std::memset(&su, 0, sizeof(su));
  su.sa_handler = on_sighup;
  sigaction(SIGHUP, &su, nullptr);
  signal(SIGPIPE, SIG_IGN);

  Logger::instance().info("powerd 启动 pid=" + std::to_string(getpid()) +
                          (dry_run ? " (dry-run)" : ""));
  Logger::instance().info("AUX: enabled=" + std::to_string(ap.enabled) +
                          " up=" + std::to_string(ap.up) + " down=" + std::to_string(ap.down) +
                          " floor=" + std::to_string(ap.floor_pct) +
                          " hyst=" + std::to_string(ap.hyst) +
                          " step=" + std::to_string(ap.step_up) + "/" + std::to_string(ap.step_down) +
                          " prime_bias=" + std::to_string(ap.prime_bias) +
                          " temp_c=" + std::to_string(ap.temp_c) +
                          " sample_ms=" + std::to_string(ap.sample_ms) +
                          " min_dwell_ms=" + std::to_string(ap.min_dwell_ms));

  // ---- CPU policy 发现 ----
  std::string cpufreq_root = cfg.get_str("POWERD_CPUBUS_ROOT", "/sys/devices/system/cpu/cpufreq");
  std::string proc_stat_path = cfg.get_str("POWERD_PROC_STAT", "/proc/stat");

  std::vector<CpuPolicy> policies = discover_cpu_policies(cpufreq_root);
  if (policies.empty()) {
    Logger::instance().warn("未发现任何 CPU policy（路径 " + cpufreq_root + "），"
                            "进入仅监控模式");
  } else {
    std::string pol_desc;
    for (const auto& p : policies) {
      if (!pol_desc.empty()) pol_desc += ", ";
      pol_desc += p.name + "(hw=" + std::to_string(p.hardware_max) +
                  ",gov=" + p.governor + ")";
    }
    Logger::instance().info("CPU policy " + std::to_string(policies.size()) + " 个：" + pol_desc);
  }

  // 快照账本路径：正常退出删除，异常退出后下次启动据此还原
  std::string ledger_path = cfg.get_str("ORIG_LEDGER", "");
  if (ledger_path.empty() && !config_path.empty()) ledger_path = config_path + ".originals";

  // 退出还原用的启动快照。抓取时机很关键：必须排在"捡旧账本并还原"之后
  // （见下面 exec_ 构造之后的账本处理），否则抓到的是上次异常退出残留的低值。
  std::vector<PolicyPlan> originals;
  originals.reserve(policies.size());

  // ---- 日用封顶（CPU_PCT_* 按簇）----
  DailyCapParams dcp;
  dcp.pct_big = static_cast<int>(cfg.get_long("CPU_PCT_BIG", 44));
  dcp.pct_mid2 = static_cast<int>(cfg.get_long("CPU_PCT_MID2", 50));
  dcp.pct_mid = static_cast<int>(cfg.get_long("CPU_PCT_MID", 48));
  dcp.pct_little = static_cast<int>(cfg.get_long("CPU_PCT_LITTLE", 60));
  std::vector<PolicyPlan> daily = compute_daily_caps(policies, dcp);
  // ── SoC 基线档案（profiles/<SoC>.toml，借鉴 CSet 的分层思路）────────────
  SocProfile soc_prof;
  if (cfg.get_bool("PROFILE_AUTO", true)) {
    std::string pdir = cfg.get_str("PROFILE_DIR", "");
    if (pdir.empty()) pdir = mod_dir + "/profiles";
    const std::string soc_key = detect_soc_key();
    soc_prof = load_profile_for_soc(pdir, soc_key);
    if (soc_prof.loaded) {
      Logger::instance().info("已加载 SoC 基线：" + soc_prof.soc + "（" + soc_prof.source +
                              "，policy 数 " + std::to_string(soc_prof.policies.size()) + "）");
    } else {
      Logger::instance().debug("未找到匹配的 SoC 基线（soc_key=" + soc_key + "，dir=" + pdir + "）");
    }
  }

  std::map<std::string, long> daily_map;
  std::string daily_desc;
  fill_daily_map(daily, &daily_map, &daily_desc);
  for (const auto& d : daily) {
    Logger::instance().debug("日封顶 " + d.policy + " hw=" + std::to_string(d.hardware_max) +
                             " cap=" + std::to_string(d.daily_cap));
  }
  if (!daily_desc.empty()) Logger::instance().info("日用封顶：" + daily_desc);

  // ---- GPU 上限 ----
  GpuDevice gpu = discover_gpu_device();
  long gpu_pct = cfg.get_long("GPU_PCT", 38);
  if (gpu_pct < 1) gpu_pct = 1;
  if (gpu_pct > 100) gpu_pct = 100;
  long gpu_cap = gpu.valid ? gpu_cap_for_pct(gpu, static_cast<int>(gpu_pct)) : 0;
  // 原始上限默认用硬件最高，而不是启动时节点当前值：上次被 SIGKILL/断电时
  // 节点可能还停在 422MHz，把 422 记成原值会在每次重启后形成棘轮（CPU 已修）。
  // ORIG_FROM_NODE=1 可退回旧语义。
  const bool orig_from_node_gpu = cfg.get_bool("ORIG_FROM_NODE", false);
  long gpu_original = (gpu.hardware_max > 0 && !orig_from_node_gpu)
                          ? gpu.hardware_max
                          : gpu.current_max;
  // GPU 下限原值：既是日志，也是巡检压回的基准。
  // 早期实现是「压到硬件最低频（下限不构成限制）」，但那会把厂商默认下限
  // （例如 300MHz）一起压掉 —— 用户看到的是「GPU 最小频率」永远比原厂低一截，
  // 表现像 bug。改为压回启动时读到的原值。
  long gpu_original_min = 0;
  if (gpu.valid && !gpu.min_path.empty()) {
    const long raw_min = read_long_file(gpu.min_path, 0);
    if (raw_min > 0) gpu_original_min = gpu.min_is_mhz ? raw_min * 1000000 : raw_min;
  }
  gpu.original_min = gpu_original_min;
  // GPU 原值账本：被 SIGKILL / 升级强杀时，卸载脚本或下次启动按它还原。
  // 只记「节点路径 + 原始 raw 值」，卸载脚本不需要理解 MHz/Hz 单位。
  if (!dry_run && gpu.valid && gpu_journal_ok) {
    const long max_raw = gpu_original > 0
                             ? (gpu.max_is_mhz ? std::max<long>(1, gpu_original / 1000000)
                                               : gpu_original)
                             : 0;
    const long min_raw = gpu_original_min > 0
                             ? (gpu.min_is_mhz ? std::max<long>(1, gpu_original_min / 1000000)
                                               : gpu_original_min)
                             : 0;
    const long pwr = gpu.max_pwrlevel_path.empty()
                         ? -1
                         : read_long_file(gpu.max_pwrlevel_path, -1);
    save_gpu_journal(mod_dir + "/run/gpu.saved", gpu.max_path, max_raw, gpu.min_path,
                     min_raw, gpu.max_pwrlevel_path, pwr);
  }
  GpuCapExecutor gpu_exec(dry_run, gpu);
  // GPU 下限巡检：厂商 perfd/fpsgo 会把 min_clock 抬起来（GPU 一直跑高频），
  // 常见于「明明封了上限但还是烫」。v1.2.5 有这个，C++ 版一直缺。
  bool gpu_boost_control = cfg.get_bool("GPU_BOOST_CONTROL", true);
  GpuMinPatrol gpu_min_patrol(dry_run);
  if (gpu.valid && !gpu.min_path.empty() && gpu_boost_control) {
    Logger::instance().info("GPU 下限维护: " + gpu.min_path +
                            " · 硬件最低 " + std::to_string(gpu.hardware_min / 1000000) + "MHz" +
                            " · 压回目标 " + std::to_string(gpu_original_min / 1000000) + "MHz" +
                            "（启动时读到的值）" +
                            (gpu.min_is_mhz ? "（MHz 单位）" : "（Hz 单位）"));
  } else if (gpu.valid) {
    Logger::instance().info("GPU 下限维护: 已关闭" +
                            std::string(gpu.min_path.empty() ? "（无下限节点）" : "（GPU_BOOST_CONTROL=0）"));
  }
  if (gpu.valid) {
    Logger::instance().info("GPU " + gpu.model + " 上限 " + std::to_string(gpu_cap / 1000000) +
                            "MHz (" + std::to_string(gpu_pct) + "% of " +
                            std::to_string(gpu.hardware_max / 1000000) + "MHz)");
  } else {
    Logger::instance().warn("未发现 GPU 频率节点，跳过 GPU 限频");
  }

  SmartController smart;
  auto configure_smart = [&]() {
    SmartParams sp;
    sp.enabled = cfg.get_str("STRATEGY", "dynamic") == "smart";
    sp.moderate_load = static_cast<int>(cfg.get_long("SMART_BAL_LOAD", 60));
    sp.heavy_load = static_cast<int>(cfg.get_long("SMART_HEAVY_LOAD", 85));
    sp.temp_high = static_cast<int>(cfg.get_long("SMART_TEMP_HIGH_C", 75));
    sp.game_hint = cfg.get_bool("SMART_GAME_HINT", true);
    sp.learn = cfg.get_bool("SMART_LEARN", true);
    sp.learn_rate = static_cast<int>(cfg.get_long("SMART_LEARN_RATE", 6));
    sp.alpha = static_cast<int>(cfg.get_long("SMART_ALPHA", 0));
    sp.alpha_min = static_cast<int>(cfg.get_long("SMART_ALPHA_MIN", -8));
    sp.alpha_max = static_cast<int>(cfg.get_long("SMART_ALPHA_MAX", 8));
    sp.cpu_cap = {{static_cast<int>(cfg.get_long("SMART_PCT_LITTLE", 0)),
                   static_cast<int>(cfg.get_long("SMART_PCT_MID", 0)),
                   static_cast<int>(cfg.get_long("SMART_PCT_MID2", 0)),
                   static_cast<int>(cfg.get_long("SMART_PCT_BIG", 0))}};
    sp.gpu_cap = static_cast<int>(cfg.get_long("SMART_PCT_GPU", 0));
    // 发布包里的 smart_presets.conf 是 SoC 建议上限；只有用户没显式设置
    // SMART_PCT_* 时才采用，页面显示与实际引擎使用同一份预设。
    if (sp.cpu_cap[0] == 0 || sp.cpu_cap[1] == 0 || sp.cpu_cap[2] == 0 ||
        sp.cpu_cap[3] == 0 || sp.gpu_cap == 0) {
      auto lower = [](std::string v) {
        for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return v;
      };
      auto trim = [](std::string v) {
        const size_t b = v.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) return std::string();
        const size_t e = v.find_last_not_of(" \t\r\n");
        return v.substr(b, e - b + 1);
      };
      const std::string soc = lower(detect_soc_key());
      std::ifstream pf(mod_dir + "/profiles/smart_presets.conf");
      std::string section, aliases, line;
      bool match = false;
      while (std::getline(pf, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
          section = lower(trim(line.substr(1, line.size() - 2)));
          aliases.clear();
          match = section == soc;
          continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = trim(line.substr(0, eq));
        const std::string v = trim(line.substr(eq + 1));
        if (k == "aliases") {
          aliases = lower(v);
          if (!match && !soc.empty()) {
            const std::string wrapped = "," + aliases + ",";
            const std::string token = "," + soc + ",";
            match = wrapped.find(token) != std::string::npos;
          }
        } else if (k == "sav" && match) {
          int a[5] = {0, 0, 0, 0, 0};
          if (std::sscanf(v.c_str(), "%d,%d,%d,%d,%d", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5) {
            if (sp.cpu_cap[3] == 0 && a[0] > 0) sp.cpu_cap[3] = a[0];
            if (sp.cpu_cap[2] == 0 && a[1] > 0) sp.cpu_cap[2] = a[1];
            if (sp.cpu_cap[1] == 0 && a[2] > 0) sp.cpu_cap[1] = a[2];
            if (sp.cpu_cap[0] == 0 && a[3] > 0) sp.cpu_cap[0] = a[3];
            if (sp.gpu_cap == 0 && a[4] > 0) sp.gpu_cap = a[4];
          }
          break;
        }
      }
    }
    smart.configure(sp, mod_dir + "/run/smart_learn.conf");
  };
  configure_smart();

  AuxController aux;
  aux.configure(ap);
  // SoC 基线的 soft_limit 是"红线"：和百分比封顶取更小者；游戏态不受它约束
  // ---- 甜点档自适应（可选）：学中间/性能簇的上限百分比 ----
  // 温度趋势预测：把「当前温度 + 斜率×horizon」喂给 AUX/FAS 的温控门限，
  // 提前 1~2 个档位降频，避免撞到阈值时已经积热（AZenith thermalcore 的简化版）。
  ThermalTrend thermal_trend;
  thermal_trend.configure(static_cast<int>(cfg.get_long("THERMAL_PREDICT_SEC", 15)),
                          cfg.get_double("THERMAL_PREDICT_MAX_C", 8.0),
                          cfg.get_double("THERMAL_LOAD_BIAS_C", 2.0),
                          cfg.get_double("THERMAL_CHARGE_BIAS_C", 1.0));
  BandCalibrator band_cal;
  const bool band_cal_on = cfg.get_bool("PROFILE_SELF_CALIBRATE", false);
  const std::string band_cal_file = mod_dir + "/run/band_learned.conf";
  if (band_cal_on) {
    band_cal.configure(static_cast<int>(cfg.get_long("PROFILE_CAL_INTERVAL_SEC", 300)),
                       static_cast<int>(cfg.get_long("PROFILE_CAL_STEP", 2)),
                       static_cast<int>(cfg.get_long("PROFILE_CAL_MIN_PCT", 50)),
                       static_cast<int>(cfg.get_long("PROFILE_CAL_MAX_PCT", 90)),
                       static_cast<int>(cfg.get_long("PROFILE_CAL_HOT_C", 75)),
                       cfg.get_long("PROFILE_CAL_PINNED_RATIO", 60) / 100.0);
    band_cal.load_from(band_cal_file);
  }

  apply_soc_soft_limit(soc_prof, policies, &daily_map);

  aux.set_policy_tops(daily_map);
  aux.init_policies(policies);

  SceneLimiterParams scene_params;
  scene_params.enabled = cfg.get_bool("SCENE_ENABLED", true);
  scene_params.static_pct = static_cast<int>(cfg.get_long("SCENE_STATIC_PCT", 100));
  scene_params.camera_pct = static_cast<int>(cfg.get_long("SCENE_CAMERA_PCT", 80));
  // APP 旧键映射到 C++ Scene 键；保留两套命名以兼容 v1.2.6。
  scene_params.navigation_pct = static_cast<int>(cfg.get_long("SCENE_NAV_PCT", cfg.get_long("SCENE_NAVIGATION_PCT", 65)));
  scene_params.reading_pct = static_cast<int>(cfg.get_long("SCENE_READING_PCT", 45));
  scene_params.social_pct = static_cast<int>(cfg.get_long("SCENE_SOCIAL_PCT", 55));
  scene_params.music_pct = static_cast<int>(cfg.get_long("SCENE_MUSIC_PCT", 40));
  scene_params.media_pct = static_cast<int>(cfg.get_long("SCENE_MEDIA_PCT", 60));
  scene_params.interactive_pct = static_cast<int>(cfg.get_long("SCENE_INTERACTIVE_PCT", 75));
  scene_params.min_dwell_sec = static_cast<int>(cfg.get_long("SCENE_MIN_DWELL_SEC", 4));
  scene_params.big_offset = static_cast<int>(cfg.get_long("SCENE_BIG_OFFSET", 0));
  // APP/WebUI 写的是老键 TOP_SHAVE / TOP_SHAVE_PROTECT_PRIME，引擎读 SCENE_ 前缀版；
  // 两个都认，避免"界面能调、引擎不读"的死开关。
  scene_params.top_shave = static_cast<int>(
      cfg.get_long("SCENE_TOP_SHAVE", cfg.get_long("TOP_SHAVE", 0)));
  scene_params.top_shave_protect_prime = cfg.get_bool(
      "SCENE_TOP_SHAVE_PROTECT_PRIME", cfg.get_bool("TOP_SHAVE_PROTECT_PRIME", true));
  // P1：按簇分档 / 作用域 / 负载动态收紧 / 统计方式
  auto apply_scene_p1 = [&](SceneLimiterParams& sp) {
    sp.prime_pct = static_cast<int>(cfg.get_long("SCENE_PRIME_PCT", sp.prime_pct));
    sp.mid_pct = static_cast<int>(cfg.get_long("SCENE_MID_PCT", sp.mid_pct));
    sp.little_pct = static_cast<int>(cfg.get_long("SCENE_LITTLE_PCT", sp.little_pct));
    sp.in_apps = cfg.get_bool("SCENE_LIMIT_IN_APPS", sp.in_apps);
    sp.in_games = cfg.get_bool("SCENE_LIMIT_IN_GAMES", sp.in_games);
    sp.dyn = cfg.get_bool("SCENE_DYN", sp.dyn);
    sp.dyn_high = static_cast<int>(cfg.get_long("SCENE_DYN_HIGH", sp.dyn_high));
    sp.dyn_low = static_cast<int>(cfg.get_long("SCENE_DYN_LOW", sp.dyn_low));
    sp.dyn_step = static_cast<int>(cfg.get_long("SCENE_DYN_STEP", sp.dyn_step));
    sp.dyn_floor_pct = static_cast<int>(cfg.get_long("SCENE_DYN_FLOOR_PCT", sp.dyn_floor_pct));
    sp.dyn_interval_ms = static_cast<int>(cfg.get_long("SCENE_DYN_INTERVAL_MS", sp.dyn_interval_ms));
    sp.stat_method = static_cast<int>(cfg.get_long("SCENE_STAT_METHOD", sp.stat_method));
  };
  apply_scene_p1(scene_params);
  SceneLimiter scene;
  scene.configure(scene_params);
  // 场景包名名单：WebUI/APP 里配的 SCENE_*_PKGS 才是权威来源，子串启发式只做兜底
  auto load_scene_packages = [&cfg]() {
    ScenePackages sp;
    sp.camera = parse_pkg_list(cfg.get_str("SCENE_CAMERA_PKGS", ""));
    sp.navigation = parse_pkg_list(cfg.get_str("SCENE_NAV_PKGS",
                                    cfg.get_str("SCENE_NAVIGATION_PKGS", "")));
    sp.reading = parse_pkg_list(cfg.get_str("SCENE_READING_PKGS", ""));
    sp.social = parse_pkg_list(cfg.get_str("SCENE_SOCIAL_PKGS", ""));
    sp.music = parse_pkg_list(cfg.get_str("SCENE_MUSIC_PKGS", ""));
    sp.media = parse_pkg_list(cfg.get_str("SCENE_MEDIA_PKGS", ""));
    return sp;
  };
  {
    const ScenePackages sp = load_scene_packages();
    scene.set_packages(sp);
    Logger::instance().info(
        std::string("场景名单: 视频 ") + std::to_string(sp.media.size()) +
        " · 音乐 " + std::to_string(sp.music.size()) +
        " · 社交 " + std::to_string(sp.social.size()) +
        " · 阅读 " + std::to_string(sp.reading.size()) +
        " · 导航 " + std::to_string(sp.navigation.size()) +
        " · 相机 " + std::to_string(sp.camera.size()) +
        (sp.empty() ? "（全空，退回包名子串启发式）" : ""));
  }
  scene.init_policies(policies);

  FasProcessBackend fas_backend(cfg.get_str("FAS_BIN", "fas-rs"), powerd::resolve_mod_path(mod_dir, cfg.get_str("FAS_RUN_DIR", "run/fas")), dry_run || cfg.get_bool("FAS_DRY_RUN", true));
  GameStateMachine gsm(takeover, exit_grace_ms, no_frame_timeout_ms, &fas_backend);
  auto apply_games_union = [&]() {
    gsm.set_games(powerd::union_games_with_overrides(games, game_overrides));
  };
  apply_games_union();
  Logger::instance().info(std::string("GAME_TAKEOVER=") +
                          (takeover == GameTakeover::kAuto ? "auto"
                           : takeover == GameTakeover::kSystem ? "system" : "fas") +
                          " GAME_EXIT_GRACE_SEC=" + std::to_string(exit_grace_ms / 1000) +
                          " FAS_NO_FRAME_TIMEOUT_SEC=" + std::to_string(no_frame_timeout_ms / 1000));

  UnifiedPlanner planner;
  SysfsExecutor exec_(dry_run, cpufreq_root);

  // 账本处理必须按这个顺序（v1.3.3 修正）：
  //   ① 存在上次异常退出（SIGKILL/断电）留下的账本 → 先按它还原频率；
  //   ② 再抓本轮启动快照（此时 scaling_max_freq 已是干净值）；
  //   ③ 最后把本轮快照落盘，正常退出时删除。
  // 旧实现把 ③ 放在 ① 之前：刚写下的账本被当成"上次的残留"用一遍再删掉，
  // 于是账本永不落地，异常退出恢复形同虚设（"越用越低"的根因仍在）。
  std::map<std::string, long> restored_now;
  bool ledger_existed = false;
  if (!dry_run && !ledger_path.empty()) {
    std::ifstream lf(ledger_path);
    if (lf) {
      ledger_existed = true;
      std::string line;
      int fixed = 0;
      while (std::getline(lf, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string pol = line.substr(0, eq);
        long v = 0;
        try { v = std::stol(line.substr(eq + 1)); } catch (...) { continue; }
        if (v <= 0 || pol.empty()) continue;
        if (exec_.write_max_freq(pol, v, 0)) {
          restored_now[pol] = v;
          fixed++;
        }
      }
      lf.close();
      if (fixed > 0) {
        Logger::instance().warn("检测到上次未正常退出，已按账本还原 " + std::to_string(fixed) +
                                " 个 policy 的上限");
      }
      // 不要 unlink：账本是「进模块前的原始上限」，正常退出/下次崩溃恢复都要用它。
      // 删掉就只能拿当前值重新猜，而当前值可能已经被自己压过（ratchet）。
    }
  }

  // ② 本轮快照：刚按账本还原的值 > 当前节点值。
  //    之前每轮重启都把「当前值」当原始值写进账本，而当前值可能已经被自己压过 ——
  //    于是每重启一次上限就再也没抬回去（实测 stop 后 max 仍是 1996800 而不是 3628800）。
  // 原始上限基线：默认用硬件最高，而不是节点当前值。
  // 节点当前值可能是「上次异常退出没恢复的限频值」或「别的限频模块压过的值」，
  // 拿它当原始值会形成 ratchet：每次启动都把低值记成基线，退出/重启后越用越低
  // （实测本机 policy6 被记成 883200，只有硬件最高的 19%）。
  // ORIG_FROM_NODE=1 可退回旧语义（e2e / 特殊场景用）。
  const bool orig_from_node = cfg.get_bool("ORIG_FROM_NODE", false);
  for (auto& p : policies) {
    const auto it = restored_now.find(p.name);
    if (it != restored_now.end()) p.current_max = it->second;
    PolicyPlan pp;
    pp.policy = p.name;
    pp.hardware_max = p.hardware_max;
    pp.hardware_min = p.hardware_min;
    pp.aux_cap = (orig_from_node || p.hardware_max <= 0) ? p.current_max : p.hardware_max;
    originals.push_back(pp);
  }
  {
    std::string desc;
    for (const auto& o : originals) {
      if (!desc.empty()) desc += ", ";
      desc += o.policy + "=" + std::to_string(o.aux_cap);
    }
    Logger::instance().info("原始上限基线：" + (desc.empty() ? "(无)" : desc) +
                            (ledger_existed ? "（来自账本）" : "") +
                            (orig_from_node ? " · 取节点当前值" : " · 取硬件最高"));
  }
  // ③ 账本只在不存在时写一次：它是"进模块之前的原始上限"，
  //    反复用当前值覆盖会让上限一路走低（ratchet）。
  if (!dry_run && !ledger_path.empty() && !ledger_existed) {
    std::ofstream lf(ledger_path, std::ios::trunc);
    if (lf) {
      for (const auto& o : originals) {
        if (o.aux_cap > 0) lf << o.policy << "=" << o.aux_cap << "\n";
      }
    }
  }


  PerfCpuSampler sampler;
  sampler.initialize(policies);


  // SCENE_STAT_METHOD：1=/proc/stat 2=/proc/schedstat 3=perf（上面这个 sampler，失败自动回落）
  CpuUtilSampler scene_stat;
  SchedStatCpuSampler scene_sched;
  const std::string schedstat_path = cfg.get_str("POWERD_SCHEDSTAT", "/proc/schedstat");

  // FAS 帧率观测 + FAS Scene 风格控制器（game_fas 态下接管限频决策）
  FasFpsObserver fas_fps(powerd::resolve_mod_path(mod_dir, cfg.get_str("FAS_RUN_DIR", "run/fas")));
  // FAS util 反馈：目标进程最重线程利用率（对齐 fas-rs cpu_common::process_monitor）。
  // 整簇 /proc/stat 负载不能当 util 用：8 核平均会把主线程的 80% 摊成 10%，
  // util 门限 min(cur×util/0.5) 会把频率一路压到底。
  ThreadUtilSampler fas_util;
  std::string fas_util_pkg;
  SceneLikeController fas_ctrl;
  // Scene/FAS 关键簇写入：主线程所在簇 min=max（fas-rs critical_policy 分支）。
  // 只锁"关键簇"，其它簇的 min 保持系统原值（不学 fas-rs 把它们压到最低频，
  // 否则音频/网络线程会被一起钉住）。
  // min 锁定的崩溃恢复账本（与 gov.saved 同款思路，见下方启动还原）
  const std::string fas_min_journal = mod_dir + "/run/fas_min.saved";
  bool fas_lock_minmax = cfg.get_bool("FAS_LOCK_MIN_MAX", false);
  // 接管模式：窗口下限按负载爬（TAKEOVER_LOAD_MIN，默认开）
  bool takeover_load_min = cfg.get_bool("TAKEOVER_LOAD_MIN", true);
  std::string min_locked_policy;
  std::map<std::string, long> fas_min_orig;   // 关键簇锁定前的 min（用于还原）
  auto unlock_min_lock = [&]() {
    if (min_locked_policy.empty()) return;
    const std::string pol = min_locked_policy;
    long restore = 0;
    const auto oi = fas_min_orig.find(pol);
    if (oi != fas_min_orig.end()) restore = oi->second;
    bool ok = false;
    for (const auto& p : policies) {
      if (p.name != pol) continue;
      if (restore <= 0) {
        restore = p.hardware_min;
        if (restore <= 0 && !p.freqs.empty()) restore = p.freqs.back();
      }
      if (restore > 0) ok = exec_.restore_min_freq(p.name, restore);
      Logger::instance().info("FAS 释放 min 锁定 " + p.name + " -> " +
                              std::to_string(restore));
      break;
    }
    if (ok) {
      ::unlink(fas_min_journal.c_str());
    } else {
      Logger::instance().log_throttled(LogLevel::kWarn, "fas_min_release_keep", 300000,
          "FAS min 释放失败，保留账本待下次重试");
    }
    fas_min_orig.erase(pol);
    min_locked_policy.clear();
  };
  // AUX 动态下限账本：policy -> 自己写入的值；aux_min_orig -> 第一次写之前的原值。
  // 退出/进游戏/释放时还原“原值”，而不是硬件最低（后者会覆盖厂商的 min）。
  const std::string aux_min_journal = mod_dir + "/run/aux_min.saved";
  std::map<std::string, long> aux_min_policies;
  std::map<std::string, long> aux_min_orig;
  auto save_aux_min = [&]() {
    if (dry_run) return;
    std::string body;
    for (const auto& kv : aux_min_policies) {
      const auto oi = aux_min_orig.find(kv.first);
      const long orig = oi == aux_min_orig.end() ? 0 : oi->second;
      if (orig > 0) {
        body += kv.first + " " + std::to_string(kv.second) + " " + std::to_string(orig) + "\n";
      }
    }
    if (body.empty()) {
      ::unlink(aux_min_journal.c_str());
      return;
    }
    std::ofstream jf(aux_min_journal, std::ios::trunc);
    if (jf) jf << body;
  };
  auto restore_aux_min = [&]() {
    int fail = 0;
    for (const auto& kv : aux_min_policies) {
      // governor 安全门：powersave/userspace 下 min 就是实际频率，往下压 min
      // 等于把频率钉到最低（8E5 模块 v1.2.0 事故），这里宁可不还原。
      bool unsafe = false;
      if (ap.gov_guard) {
        for (const auto& p : policies) {
          if (p.name != kv.first) continue;
          const std::string g = powerd::read_text_file(p.base_path + "/scaling_governor", "");
          unsafe = (g == "powersave" || g == "userspace");
          break;
        }
      }
      if (unsafe) continue;
      const auto oi = aux_min_orig.find(kv.first);
      const long orig = oi == aux_min_orig.end() ? 0 : oi->second;
      if (orig <= 0) continue;   // 没记到原值：宁可不动，也不写硬件最低
      const long cur = read_long_file(scaling_min_freq_path(kv.first, cpufreq_root), 0);
      // 只收回自己写的值：被厂商/FAS 改过就说明不该我们管了
      if (cur <= 0 || cur != kv.second) continue;
      if (!exec_.restore_min_freq(kv.first, orig)) ++fail;
    }
    aux_min_policies.clear();
    aux_min_orig.clear();
    if (!dry_run) {
      if (fail == 0) {
        ::unlink(aux_min_journal.c_str());
      } else {
        Logger::instance().log_throttled(LogLevel::kWarn, "aux_min_release_keep", 300000,
            "AUX 下限释放失败 " + std::to_string(fail) + " 项，保留账本待下次重试");
      }
    }
  };
  // ---- 频率接管（LIMIT_MODE=scene）：每簇 min/max 都归引擎 ----
  // 术语：这才是「动态调频」；AUX（辅助调速器）只搬上限。
  // 账本 run/takeover_min.saved 记 "policy 写入值 还原值"，退出/崩溃/切模式都能收回窗口。
  const std::string takeover_min_journal = mod_dir + "/run/takeover_min.saved";
  FreqTakeover freq_takeover;
  {
    TakeoverParams tp;
    const std::string lm0 = cfg.get_str("LIMIT_MODE", "basic");
    tp.enabled = (lm0 == "scene" || lm0 == "takeover");
    tp.min_step_pct = cfg.get_long("TAKEOVER_MIN_STEP_PCT", 4);
    tp.min_dwell_ms = cfg.get_long("TAKEOVER_MIN_DWELL_SEC", 3) * 1000;
    tp.min_pct = cfg.get_long("TAKEOVER_MIN_PCT", 0);
    tp.min_floor_only = cfg.get_bool("TAKEOVER_MIN_FLOOR_ONLY", false);
    tp.write_min = cfg.get_bool("TAKEOVER_WRITE_MIN", false);
    freq_takeover.configure(tp);
    if (tp.enabled) {
      Logger::instance().info(std::string("频率接管已开启（LIMIT_MODE=scene）：") +
                              (tp.write_min ? "每簇 min/max 由引擎接管" : "只接管每簇上限，min 交回系统") + "，下限步进 " +
                              std::to_string(tp.min_step_pct) + "% · dwell " +
                              std::to_string(tp.min_dwell_ms / 1000) + "s · 全局下限 " +
                              (tp.min_pct > 0 ? std::to_string(tp.min_pct) + "%" : std::string("(按 profile)")));
    }
  }
  // policy -> {自己写入的 min, 接管前的原值}
  std::map<std::string, std::pair<long, long>> takeover_min_saved;
  auto save_takeover_min = [&]() {
    if (dry_run) return;
    if (takeover_min_saved.empty()) {
      ::unlink(takeover_min_journal.c_str());
      return;
    }
    std::ofstream jf(takeover_min_journal, std::ios::trunc);
    if (!jf) return;
    for (const auto& kv : takeover_min_saved) {
      if (kv.second.first > 0 && kv.second.second > 0) {
        jf << kv.first << " " << kv.second.first << " " << kv.second.second << "\n";
      }
    }
  };
  auto policy_gov_unsafe = [&](const std::string& name) -> bool {
    if (!ap.gov_guard) return false;
    for (const auto& p : policies) {
      if (p.name != name) continue;
      const std::string g = powerd::read_text_file(p.base_path + "/scaling_governor", "");
      return g == "powersave" || g == "userspace";
    }
    return false;
  };
  auto restore_takeover_min = [&]() {
    int fail = 0;
    for (const auto& kv : takeover_min_saved) {
      const long written = kv.second.first;
      const long restore = kv.second.second;
      if (written <= 0 || restore <= 0) continue;
      if (policy_gov_unsafe(kv.first)) continue;   // powersave 下 min 就是实际频率，别动
      const std::string node = cpufreq_root + "/" + kv.first + "/scaling_min_freq";
      const long cur = read_long_file(node, 0);
      // 只收回自己写的值：被厂商/FAS 改过就说明不该我们管了
      if (cur > 0 && cur != written) continue;
      int werr = 0;
      if (write_sysfs_node(node, std::to_string(restore), &werr)) {
        Logger::instance().info("频率接管窗口已还原 " + kv.first + " min -> " +
                                std::to_string(restore));
      } else {
        ++fail;
      }
    }
    takeover_min_saved.clear();
    freq_takeover.reset();
    if (!dry_run) {
      if (fail == 0) {
        ::unlink(takeover_min_journal.c_str());
      } else {
        Logger::instance().log_throttled(LogLevel::kWarn, "takeover_release_keep", 300000,
            "接管窗口释放失败 " + std::to_string(fail) + " 项，保留账本待下次重试");
      }
    }
  };

  ConfigLikeAdapter cfg_like(cfg);
  fas_ctrl.configure(build_fas_params(cfg_like));
  fas_ctrl.set_policy_tops(daily_map);   // CPU_PCT_* 是 FAS 的硬上限
  fas_ctrl.init_policies(policies);

  // ---- 日常调速器（CPU_GOVERNOR，留空表示不修改）----
  std::string want_gov = cfg.get_str("CPU_GOVERNOR", "");
  std::vector<std::pair<std::string, std::string>> gov_original;
  // 上次异常退出留下的 governor 改动：只在当前值还是我们写进去的那个值时还原
  {
    const std::string gov_journal0 = mod_dir + "/run/gov.saved";
    std::ifstream jf(gov_journal0);
    if (jf) {
      std::string line;
      int fail = 0;
      while (std::getline(jf, line)) {
        std::istringstream iss(line);
        std::string pol, oldg, newg;
        if (!(iss >> pol >> oldg >> newg)) continue;
        const std::string node = cpufreq_root + "/" + pol + "/scaling_governor";
        const std::string cur = read_text_file(node, "");
        if (cur.empty()) { ++fail; continue; }      // 节点未就绪：保留重试
        if (cur != newg) continue;                  // 已被用户/系统改过，视为已处理
        int werr = 0;
        if (write_sysfs_node(node, oldg, &werr)) {
          Logger::instance().info("检测到上次未正常退出，调速器已还原 " + pol + " -> " + oldg);
        } else {
          ++fail;
        }
      }
      jf.close();
      if (fail == 0) {
        ::unlink(gov_journal0.c_str());
      } else {
        Logger::instance().log_throttled(LogLevel::kWarn, "gov_journal_keep", 300000,
            "调速器账本有 " + std::to_string(fail) + " 项恢复失败，保留待下次重试");
      }
    }
  }

  // 上次异常退出留下的 min 锁定：只在当前值还是我们写进去的那个值时还原
  // （与 gov.saved 同款思路：不做无条件还原，避免覆盖用户的改动）
  {
    std::ifstream mj(fas_min_journal);
    if (mj) {
      std::string line;
      int fail = 0;
      while (std::getline(mj, line)) {
        std::istringstream iss(line);
        std::string pol;
        long locked = 0, restore = 0;
        if (!(iss >> pol >> locked >> restore)) continue;
        if (locked <= 0 || restore <= 0) continue;
        const std::string node = cpufreq_root + "/" + pol + "/scaling_min_freq";
        const long cur = read_long_file(node, 0);
        if (cur <= 0) { ++fail; continue; }   // 节点未就绪：保留重试
        if (cur != locked) continue;   // 已经不是我们写的值，别动
        int werr = 0;
        if (write_sysfs_node(node, std::to_string(restore), &werr)) {
          Logger::instance().info("检测到上次未正常退出，min 锁定已还原 " + pol + " -> " +
                                  std::to_string(restore));
        } else {
          ++fail;
        }
      }
      mj.close();
      if (fail == 0) {
        ::unlink(fas_min_journal.c_str());
      } else {
        Logger::instance().log_throttled(LogLevel::kWarn, "fas_min_journal_keep", 300000,
            "FAS min 账本有 " + std::to_string(fail) + " 项恢复失败，保留待下次重试");
      }
    }
  }

  // 上次异常退出留下的 AUX 动态下限：只在当前值还是我们写进去的那个值时还原
  {
    std::ifstream aj(aux_min_journal);
    if (aj) {
      std::string line;
      int fail = 0;
      while (std::getline(aj, line)) {
        std::istringstream iss(line);
        std::string pol;
        long locked = 0, restore = 0;
        if (!(iss >> pol >> locked >> restore)) continue;
        if (locked <= 0 || restore <= 0) continue;
        const std::string node = cpufreq_root + "/" + pol + "/scaling_min_freq";
        const long cur = read_long_file(node, 0);
        if (cur <= 0) { ++fail; continue; }
        if (cur != locked) continue;   // 已被系统改过，别动
        int werr = 0;
        if (write_sysfs_node(node, std::to_string(restore), &werr)) {
          Logger::instance().info("检测到上次未正常退出，AUX 下限已还原 " + pol + " -> " +
                                  std::to_string(restore));
        } else {
          ++fail;
        }
      }
      aj.close();
      if (fail == 0) {
        ::unlink(aux_min_journal.c_str());
      } else {
        Logger::instance().log_throttled(LogLevel::kWarn, "aux_min_journal_keep", 300000,
            "AUX 下限账本有 " + std::to_string(fail) + " 项恢复失败，保留待下次重试");
      }
    }
  }

  // 上次异常退出留下的频率接管窗口：只在当前值还是我们写进去的那个值时还原
  {
    std::ifstream tj(takeover_min_journal);
    if (tj) {
      std::string line;
      int fail = 0;
      while (std::getline(tj, line)) {
        std::istringstream iss(line);
        std::string pol;
        long written = 0, restore = 0;
        if (!(iss >> pol >> written >> restore)) continue;
        if (written <= 0 || restore <= 0) continue;
        const std::string node = cpufreq_root + "/" + pol + "/scaling_min_freq";
        const long cur = read_long_file(node, 0);
        if (cur <= 0) { ++fail; continue; }
        if (cur != written) continue;
        int werr = 0;
        if (write_sysfs_node(node, std::to_string(restore), &werr)) {
          Logger::instance().info("检测到上次未正常退出，接管窗口已还原 " + pol + " -> " +
                                  std::to_string(restore));
        } else {
          ++fail;
        }
      }
      tj.close();
      if (fail == 0) {
        ::unlink(takeover_min_journal.c_str());
      } else {
        Logger::instance().log_throttled(LogLevel::kWarn, "takeover_journal_keep", 300000,
            "接管窗口账本有 " + std::to_string(fail) + " 项恢复失败，保留待下次重试");
      }
    }
  }

  // min 一律不碰：连「把旧残留放回最低档」也不做。
  // 系统调度（perfd / walt / 厂商策略）要靠 scaling_min_freq 表达自己的下限意图，
  // 我们写任何值都是在替它做决定 —— 用户明确要求「只锁 max，mini 不管」。
  // 需要收尾时只读不写：清理动作交给系统或用户手动。
  if (false && !dry_run && !freq_takeover.params().write_min && !cfg.get_bool("AUX_DYN_MIN", false)) {
    int cleaned = 0;
    for (const auto& p : policies) {
      long hw_min = p.hardware_min;
      if (hw_min <= 0 && !p.freqs.empty()) hw_min = p.freqs.back();
      if (hw_min <= 0) continue;
      const std::string node = cpufreq_root + "/" + p.name + "/scaling_min_freq";
      const long cur = read_long_file(node, 0);
      if (cur <= 0 || cur <= hw_min) continue;
      const std::string gov = read_text_file(p.base_path + "/scaling_governor", "");
      if (gov == "powersave" || gov == "userspace") continue;   // 那两个调速器下 min 就是实际频率
      int werr = 0;
      if (write_sysfs_node(node, std::to_string(hw_min), &werr)) {
        cleaned++;
        Logger::instance().info("清理旧版 min 残留 " + p.name + " " + std::to_string(cur) +
                                " -> " + std::to_string(hw_min) + "（min 交回系统）");
      }
    }
    if (cleaned > 0) {
      Logger::instance().info("min 不再由本模块管理，已把 " + std::to_string(cleaned) +
                              " 个簇的下限放回硬件最低档");
    }
  }

  // 系统默认调速器快照：进游戏发现"没有风驰接管"时用它恢复
  std::vector<std::pair<std::string, std::string>> sys_gov_default;
  for (const auto& p : policies) {
    const std::string g = read_text_file(p.base_path + "/scaling_governor", "");
    if (!g.empty()) sys_gov_default.emplace_back(p.name, g);
  }
  std::vector<std::string> changed_gov;
  if (!want_gov.empty()) {
    for (const auto& p : policies) {
      const std::string node = p.base_path + "/scaling_governor";
      const std::string avail = p.base_path + "/scaling_available_governors";
      const std::string cur = read_text_file(node, "");
      if (cur.empty()) continue;
      const std::string list = read_text_file(avail, "");
      if (!list.empty() && list.find(want_gov) == std::string::npos) {
        Logger::instance().warn("调速器 " + want_gov + " 不在 " + p.name + " 可用列表，跳过");
        continue;
      }
      gov_original.emplace_back(p.name, cur);
      if (cur == want_gov) continue;
      if (dry_run) {
        changed_gov.push_back(p.name);
        continue;
      }
      int werr = 0;
      if (!write_sysfs_node(node, want_gov, &werr)) {
        Logger::instance().log_throttled(LogLevel::kWarn, "gov_write:" + node, 60000,
                                         "调速器写入失败 " + node + "（" + std::to_string(werr) + " " +
                                std::strerror(werr) + "）");
        if (werr == EACCES || werr == EPERM || werr == EROFS) {
          Logger::instance().log_throttled(LogLevel::kWarn, "gov_ro:" + node, 300000,
                                           "该机型 scaling_governor 受 SELinux/驱动只读保护，"
                                           "把日用调速器设为「不干预」即可");
        }
        gov_original.pop_back();   // 没写成功就不要登记为"已切换"，退出时也不必回写
        continue;
      }
      changed_gov.push_back(p.name);
    }
  }

  // 把本次 governor 改动落账：正常退出会删；被 SIGKILL 后下次启动据此还原
  const std::string gov_journal = mod_dir + "/run/gov.saved";
  if (!dry_run && !changed_gov.empty()) {
    std::ofstream gf(gov_journal, std::ios::trunc);
    if (gf) {
      // 这里绝对不能 unlink：旧代码在写账循环里把正在写的文件删掉了，
      // 结果是 run/gov.saved 永远不存在，启动时的"崩溃后还原 governor"是死代码。
      for (const auto& n : changed_gov) {
        for (const auto& g : gov_original) {
          if (g.first == n) gf << n << " " << g.second << " " << want_gov << "\n";
        }
      }
    }
  }

  if (!changed_gov.empty()) {
    std::string names;
    for (const auto& n : changed_gov) { if (!names.empty()) names += ", "; names += n; }
    Logger::instance().info(std::string(dry_run ? "dry-run: " : "") +
                            "调速器切换为 " + want_gov + "（" + names + "）");
  }

  // status.gpu_result 只发布 GPU 型号，APP 首页直接展示型号即可。
  auto gpu_status_text = [&]() -> std::string {
    if (!gpu.valid) return "unknown";
    return gpu.model.empty() ? std::string("GPU") : gpu.model;
  };

  // ---- 内核调速器参数（GOV_P_<POLICY>_<PARAM>）----
  // 总开关 GOV_TUNE_ENABLED 默认关闭；关闭时完全不碰内核节点。
  std::vector<std::pair<std::string, std::string>> gov_param_backup;  // SoC profile 参数原值
  std::vector<std::pair<std::string, std::string>> gov_desired;       // SoC profile 参数期望值
  std::vector<std::pair<std::string, std::string>> gov_tune_backup;   // GOV_P_* 参数原值
  std::vector<std::pair<std::string, std::string>> gov_tune_desired;  // GOV_P_* 参数期望值
  bool gov_tune = cfg.get_bool("GOV_TUNE_ENABLED", false);
  // CPU_GOVERNOR 留空（不干预）时也允许调参：用每个 policy 当前的 governor 名
  // （本机是 walt）。否则 GOV_P_* 只在「强制切了调速器」时才生效，用户改了半天没反应。
  auto apply_gov_tune = [&]() {
    if (!gov_tune || dry_run) return;
    // node2 = 别名节点：同一语义在不同调速器下名字不同。
    // walt 没有 up_threshold/down_threshold/freq_step，它的「升频阈值」是 hispeed_load，
    // 「跳变目标」是 hispeed_freq，「升频节奏」是 up_rate_limit_us —— 不认这几个，
    // 在 walt 机器上 GOV_P_* 就是一堆空转的配置。
    struct ParamMap { const char* key; const char* node; const char* node2; };
    static const ParamMap kParams[] = {
        {"UP_THRESHOLD", "up_threshold", "hispeed_load"},
        {"DOWN_THRESHOLD", "down_threshold", nullptr},
        {"FREQ_STEP", "freq_step", nullptr},
        {"SAMPLING_RATE", "sampling_rate", nullptr},
        {"IGNORE_NICE_LOAD", "ignore_nice_load", nullptr},
        {"HISPEED_FREQ", "hispeed_freq", nullptr},
        {"HISPEED_COND_FREQ", "hispeed_cond_freq", nullptr},
        {"UP_RATE_LIMIT_US", "up_rate_limit_us", nullptr},
        {"DOWN_RATE_LIMIT_US", "down_rate_limit_us", nullptr},
        {"PREDICTION", "pl", nullptr},
        {"ADAPTIVE_HIGH_FREQ", "adaptive_high_freq", nullptr},
        {"ADAPTIVE_LOW_FREQ", "adaptive_low_freq", nullptr},
    };
    int applied = 0;
    for (const auto& pol : policies) {
      const std::string pol_gov = want_gov.empty()
                                      ? read_text_file(pol.base_path + "/scaling_governor", "")
                                      : want_gov;
      if (pol_gov.empty()) continue;
      // 键名两种写法都认：GOV_P_POLICY0_UP_THRESHOLD（大写，与 conf/文档一致）
      // 和 GOV_P_policy0_UP_THRESHOLD（小写，早期代码生成的写法）。
      std::string pol_upper = pol.name;
      for (char& c : pol_upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      for (const auto& pm : kParams) {
        std::string key = std::string("GOV_P_") + pol_upper + "_" + pm.key;
        if (!cfg.has(key)) {
          key = std::string("GOV_P_") + pol.name + "_" + pm.key;
          if (!cfg.has(key)) continue;
        }
        const std::string value = cfg.get_str(key, "");
        if (value.empty()) continue;
        // 节点可能在 <policy>/<governor>/ 下，也可能直接挂在 <policy>/
        std::string path;
        for (const char* node : {pm.node, pm.node2}) {
          if (node == nullptr) continue;
          std::string cand = pol.base_path + "/" + pol_gov + "/" + node;
          if (!read_text_file(cand, "").empty()) { path = cand; break; }
          cand = pol.base_path + "/" + node;
          if (!read_text_file(cand, "").empty()) { path = cand; break; }
        }
        if (path.empty()) continue;
        const std::string old = read_text_file(path, "");
        if (old == value) continue;
        if (dry_run) {
          Logger::instance().debug("dry-run: 内核参数 " + path + " " + old + " -> " + value);
          ++applied;
          continue;
        }
        // 用带 chmod 兜底的写法：walt 的 hispeed_freq / adaptive_* 是 0444
        int werr = 0;
        if (!write_sysfs_node(path, value, &werr)) continue;
        gov_tune_backup.emplace_back(path, old);
        gov_tune_desired.emplace_back(path, value);
        Logger::instance().info("内核参数 " + path + " " + old + " -> " + value);
        ++applied;
      }
    }
    if (applied > 0) {
      Logger::instance().info("内核参数应用 " + std::to_string(applied) + " 项（" + want_gov + "）");
    }
  };
  apply_gov_tune();
  if (!dry_run && gov_tune_journal_ok && !gov_tune_backup.empty()) {
    save_kv_journal(mod_dir + "/run/gov_tune.saved", gov_tune_backup);
  }

  // ── SoC 基线里的调速器参数（日常档：target_loads / hispeed_freq / *rate_limit_us）──
  if (soc_prof.loaded && cfg.get_bool("PROFILE_GOV_PARAMS", true) && !dry_run) {
    int applied_p = 0;
    for (const auto& p : policies) {
      const PolicyProfile* pp = soc_prof.policy(p.name);
      if (!pp) continue;
      const std::string gov = read_text_file(p.base_path + "/scaling_governor", "");
      if (gov.empty()) continue;
      const std::string base = p.base_path + "/" + gov;
      auto apply = [&](const char* node, const std::string& val) {
        if (val.empty()) return;
        // 参数可能在 <policy>/<gov>/ 下，也可能直接挂在 <policy>/（各 ROM 不同）
        std::string path = base + "/" + node;
        struct stat stt {};
        if (::stat(path.c_str(), &stt) != 0) {
          path = p.base_path + "/" + node;
          if (::stat(path.c_str(), &stt) != 0) return;   // 这个 governor 没这个参数，跳过
        }
        const std::string old = read_text_file(path, "");
        if (old.empty() || old == val) return;
        int werr = 0;
        if (write_sysfs_node(path, val, &werr)) {
          gov_param_backup.emplace_back(path, old);
          // 也登记为"期望值"：厂商 perfd 会把 hispeed_freq 改回自己的值，
          // 不登记就只在启动那几秒生效（实测写进去几秒后被打回原厂值）。
          gov_desired.emplace_back(path, val);
          ++applied_p;
        }
      };
      apply("target_loads", pp->target_loads);
      if (pp->hispeed_freq >= 0) apply("hispeed_freq", std::to_string(pp->hispeed_freq));
      if (pp->up_rate_limit_us >= 0) apply("up_rate_limit_us", std::to_string(pp->up_rate_limit_us));
      if (pp->down_rate_limit_us >= 0) apply("down_rate_limit_us", std::to_string(pp->down_rate_limit_us));
      // walt 的跃迁三件套：阈值 / 目标频 / 条件起点。少写任何一个，walt 就退回"98% 才升频、
      // 一次只爬一档"的原厂行为（实测就是游戏里 30fps 卡着不动）。
      if (pp->hispeed_load >= 0) apply("hispeed_load", std::to_string(pp->hispeed_load));
      if (pp->hispeed_cond_freq >= 0) apply("hispeed_cond_freq", std::to_string(pp->hispeed_cond_freq));
      if (pp->pl >= 0) apply("pl", std::to_string(pp->pl));
      if (pp->rtg_boost_freq >= 0) apply("rtg_boost_freq", std::to_string(pp->rtg_boost_freq));
      if (!pp->boost.empty()) apply("boost", pp->boost);
    }
    if (applied_p > 0) {
      Logger::instance().info("SoC 基线已写入调速器参数 " + std::to_string(applied_p) + " 项");
    }
  }
  // 调速器参数账本：被 SIGKILL 时下次启动 / 卸载脚本按它还原
  if (!dry_run && gov_param_journal_ok && !gov_param_backup.empty()) {
    save_kv_journal(mod_dir + "/run/gov_param.saved", gov_param_backup);
  }


  // 启动即应用 GPU 上限（只在上限真正变化时写节点）
  if (gpu.valid && gpu_cap > 0 && !smart.enabled()) {
    gpu_exec.apply(gpu_cap, gpu_original);
    Logger::instance().debug("GPU 上限写入 " + std::to_string(gpu_cap));
  }

  // ---- 主循环 ----
  const std::string perm_journal = mod_dir + "/run/game_perms.saved";
  restore_perm_journal(perm_journal);   // 上次异常退出留下的放权，先收回
  std::vector<PermOp> game_perms;

  // 智能监控需要的一轮指标：每轮算完随状态一起发布（WebUI 一次 fork 读完）
  double round_util = 0.0;
  double round_fps = 0.0;
  int round_cpu_temp = 0;
  int round_batt_temp = 0;
  std::string foreground_snapshot;
  auto publish_state = [&](GameState gs, const std::string& pkg, long seen) {
    if (!daemon_mode) return;
    DaemonState st;
    st.state = gs == GameState::kNormal ? "normal" : "game";
    st.game_proc = st.state == "game" ? "game" : "none";
    st.game_pkg = pkg;
    st.last_seen = std::to_string(seen);
    st.gpu_result = gpu_status_text();
    // 对外暴露真实场景名（social/media/...），App 与 WebUI 读同一个值；
    // 旧版只给 active/interactive，App 无法显示当前场景，看起来“配置没生效”。
    st.scene = scene.active() ? scene_kind_name(scene.scene()) : "interactive";
    // 型号不会变：getprop 每次要 fork 2~3 个子进程，缓存一次即可
    static const std::string soc_model_cached = detect_soc_model();
    st.soc = soc_model_cached;
    st.screen = g_screen_off ? "off" : "on";
    // ── 扩展字段（智能监控）──
    st.fg = foreground_snapshot;
    st.limit_mode = freq_takeover.enabled() ? "scene" : (dry_run ? "off" : cfg.get_str("LIMIT_MODE", "basic"));
    st.aux_mode = ap.scene_mode ? "scene" : "step";
    st.band_pct = band_cal_on ? std::to_string(band_cal.soft_pct()) : std::string();
    st.util = round_util > 0 ? std::to_string(round_util).substr(0, 5) : std::string();
    st.fps = round_fps > 0 ? std::to_string(round_fps).substr(0, 5) : std::string();
    st.cpu_temp = round_cpu_temp > 0 ? std::to_string(round_cpu_temp) : std::string();
    st.batt_temp = round_batt_temp > 0 ? std::to_string(round_batt_temp) : std::string();
    st.min_lock = min_locked_policy;
    st.takeover = (freq_takeover.enabled() && gs == GameState::kNormal) ? "1" : "0";
    st.strategy = cfg.get_str("STRATEGY", "dynamic");
    st.smart_state = smart.enabled() ? smart.state_name() : "";
    st.smart_alpha = smart.enabled() ? std::to_string(smart.alpha()) : "";
    // 去抖：内容没变时不要每轮重写两个文件（rename 会产生 inotify 事件和 IO），
    // 但最多 10 秒必写一次，App 才能用 mtime 判断守护是否活着。
    static std::string last_sig;
    static long last_pub_ms = 0;
    const std::string sig = st.state + "|" + st.game_pkg + "|" + st.scene + "|" + st.screen +
                            "|" + st.fg + "|" + st.util + "|" + st.fps + "|" + st.cpu_temp +
                            "|" + st.batt_temp + "|" + st.band_pct + "|" + st.takeover +
                            "|" + st.min_lock + "|" + st.limit_mode + "|" + st.aux_mode +
                            "|" + st.gpu_result;
    const long nowp = now_ms();
    if (sig == last_sig && last_pub_ms > 0 && nowp - last_pub_ms < 10000) return;
    last_sig = sig;
    last_pub_ms = nowp;
    daemon.publish(st);
  };
  publish_state(GameState::kNormal, "", now_ms());
  daemon_notify(ready_fd, "READY " + std::to_string(::getpid()));
  ready_fd = -1;
  bool was_fas_active = false;
  while (!g_stop.load()) {
    if (g_reload.exchange(false)) {
      Logger::instance().info("收到 SIGHUP，重新加载配置");
      if (!config_path.empty()) {
        std::string err;
        cfg.load_file(config_path, &err);
      }
      // LIMIT_MODE 的 off 语义决定 dry_run，而 dry_run 已在启动时固化到执行器 /
      // GPU 控制器 / 权限放权路径里，运行中翻转会留下「一半写、一半不写」的状态。
      // 干净退出（退出路径会还原全部频率/权限/GPU），由看门狗按新配置重新拉起：
      // off 时看门狗本就不拉起，正好停住；off→非 off 则自动重建写入上下文。
      const bool off_now = cfg.get_str("LIMIT_MODE", "basic") == "off";
      if (off_now != limit_off_at_start) {
        Logger::instance().warn(std::string("LIMIT_MODE 切换为 ") +
                                (off_now ? "off（只监控）" : "非 off") +
                                "：重启守护以重建写入上下文");
        g_stop.store(true);
        break;
      }
      ap.enabled = cfg.get_bool("AUX_ENABLED", ap.enabled);
      ap.up = static_cast<int>(cfg.get_long("AUX_UP", ap.up));
      ap.down = static_cast<int>(cfg.get_long("AUX_DOWN", ap.down));
      ap.floor_pct = static_cast<int>(cfg.get_long("AUX_FLOOR", ap.floor_pct));
      ap.hyst = static_cast<int>(cfg.get_long("AUX_HYST", ap.hyst));
      ap.min_dwell_ms = static_cast<int>(cfg.get_long("AUX_MIN_DWELL_SEC", ap.min_dwell_ms / 1000)) * 1000;
      ap.sample_ms = static_cast<int>(cfg.get_long("AUX_SAMPLE_MS", ap.sample_ms));
      if (ap.sample_ms < 100) ap.sample_ms = 100;
      // 这几个早期漏了重载：改了必须重启守护才生效，表现像"设置不保存"
      ap.step_up = static_cast<int>(cfg.get_long("AUX_STEP_UP", ap.step_up));
      ap.step_down = static_cast<int>(cfg.get_long("AUX_STEP_DOWN", ap.step_down));
      ap.prime_bias = static_cast<int>(cfg.get_long("AUX_PRIME_BIAS", ap.prime_bias));
      ap.temp_c = static_cast<int>(cfg.get_long("AUX_TEMP_C", ap.temp_c));
      ap.dyn_min = cfg.get_bool("AUX_DYN_MIN", ap.dyn_min);
      ap.min_ratio = static_cast<int>(cfg.get_long("AUX_MIN_RATIO", ap.min_ratio));
      ap.min_ratio_prime = static_cast<int>(cfg.get_long("AUX_MIN_RATIO_PRIME", ap.min_ratio_prime));
      ap.min_ratio_mid = static_cast<int>(cfg.get_long("AUX_MIN_RATIO_MID", ap.min_ratio_mid));
      ap.min_ratio_little = static_cast<int>(cfg.get_long("AUX_MIN_RATIO_LITTLE", ap.min_ratio_little));
      ap.ramp_up_mhz = static_cast<int>(cfg.get_long("AUX_RAMP_UP_MHZ", ap.ramp_up_mhz));
      ap.ramp_down_mhz = static_cast<int>(cfg.get_long("AUX_RAMP_DOWN_MHZ", ap.ramp_down_mhz));
      ap.scene_mode = cfg.get_str("AUX_MODE", ap.scene_mode ? "scene" : "step") != "step";
      ap.load_low = static_cast<int>(cfg.get_long("AUX_LOAD_LOW", ap.load_low));
      ap.load_mid = static_cast<int>(cfg.get_long("AUX_LOAD_MID", ap.load_mid));
      ap.load_high = static_cast<int>(cfg.get_long("AUX_LOAD_HIGH", ap.load_high));
      ap.pct_low = static_cast<int>(cfg.get_long("AUX_PCT_LOW", ap.pct_low));
      ap.pct_mid = static_cast<int>(cfg.get_long("AUX_PCT_MID", ap.pct_mid));
      ap.pct_high = static_cast<int>(cfg.get_long("AUX_PCT_HIGH", ap.pct_high));
      ap.min_floor_only = cfg.get_bool("AUX_MIN_FLOOR_ONLY", ap.min_floor_only);
      ap.gov_guard = cfg.get_bool("AUX_GOV_GUARD", ap.gov_guard);
      game_keep_visible = cfg.get_bool("GAME_KEEP_VISIBLE", game_keep_visible);
      game_keep_bg = cfg.get_bool("GAME_KEEP_BG", game_keep_bg);
      game_keep_bg_cur = game_keep_bg;
      gpu_boost_control = cfg.get_bool("GPU_BOOST_CONTROL", gpu_boost_control);
      const bool gov_tune_was = gov_tune;
      gov_tune = cfg.get_bool("GOV_TUNE_ENABLED", gov_tune);
      if (gov_tune_was && !gov_tune) {
        for (const auto& kv : gov_tune_backup) {
          const std::string cur = read_text_file(kv.first, "");
          if (!cur.empty()) write_sysfs_node(kv.first, kv.second, nullptr);
        }
        gov_tune_backup.clear();
        gov_tune_desired.clear();
        ::unlink((mod_dir + "/run/gov_tune.saved").c_str());
        Logger::instance().info("内核参数调整已关闭：GOV_P_* 已还原");
      } else if (!gov_tune_was && gov_tune) {
        apply_gov_tune();
        if (!dry_run && gov_tune_journal_ok) {
          save_kv_journal(mod_dir + "/run/gov_tune.saved", gov_tune_backup);
        }
      }

      configure_smart();

      // 主旋钮 CPU_PCT_* / GPU_PCT 必须在这里重算：它们只在启动时算过一次，
      // APP 改"日用封顶"后只发 SIGHUP，不重算就永远是旧值。
      dcp.pct_big = static_cast<int>(cfg.get_long("CPU_PCT_BIG", dcp.pct_big));
      dcp.pct_mid2 = static_cast<int>(cfg.get_long("CPU_PCT_MID2", dcp.pct_mid2));
      dcp.pct_mid = static_cast<int>(cfg.get_long("CPU_PCT_MID", dcp.pct_mid));
      dcp.pct_little = static_cast<int>(cfg.get_long("CPU_PCT_LITTLE", dcp.pct_little));
      daily = compute_daily_caps(policies, dcp);
      fill_daily_map(daily, &daily_map, &daily_desc);
          apply_soc_soft_limit(soc_prof, policies, &daily_map);
      aux.set_policy_tops(daily_map);
      gpu_pct = cfg.get_long("GPU_PCT", gpu_pct);
      if (gpu_pct < 1) gpu_pct = 1;
      if (gpu_pct > 100) gpu_pct = 100;
      gpu_cap = gpu.valid ? gpu_cap_for_pct(gpu, static_cast<int>(gpu_pct)) : 0;
      Logger::instance().info("热重载：日用封顶 " + (daily_desc.empty() ? std::string("(空)") : daily_desc) +
                              " · GPU " + std::to_string(gpu_cap / 1000000) + "MHz");
      aux.configure(ap);
      aux.init_policies(policies);

      // SIGHUP 必须同步刷新所有控制器；否则 scene/FAS 会继续使用旧配置，
      // 造成“配置已重载但策略未生效”的状态残留。
      scene_params.enabled = cfg.get_bool("SCENE_ENABLED", scene_params.enabled);
      scene_params.static_pct = static_cast<int>(cfg.get_long("SCENE_STATIC_PCT", scene_params.static_pct));
      scene_params.camera_pct = static_cast<int>(cfg.get_long("SCENE_CAMERA_PCT", scene_params.camera_pct));
      scene_params.navigation_pct = static_cast<int>(cfg.get_long("SCENE_NAV_PCT", cfg.get_long("SCENE_NAVIGATION_PCT", scene_params.navigation_pct)));
      scene_params.reading_pct = static_cast<int>(cfg.get_long("SCENE_READING_PCT", scene_params.reading_pct));
      scene_params.social_pct = static_cast<int>(cfg.get_long("SCENE_SOCIAL_PCT", scene_params.social_pct));
      scene_params.music_pct = static_cast<int>(cfg.get_long("SCENE_MUSIC_PCT", scene_params.music_pct));
      scene_params.media_pct = static_cast<int>(cfg.get_long("SCENE_MEDIA_PCT", scene_params.media_pct));
      scene_params.interactive_pct = static_cast<int>(cfg.get_long("SCENE_INTERACTIVE_PCT", scene_params.interactive_pct));
      scene_params.min_dwell_sec = static_cast<int>(cfg.get_long("SCENE_MIN_DWELL_SEC", scene_params.min_dwell_sec));
      scene_params.big_offset = static_cast<int>(cfg.get_long("SCENE_BIG_OFFSET", scene_params.big_offset));
      scene_params.top_shave = static_cast<int>(
          cfg.get_long("SCENE_TOP_SHAVE", cfg.get_long("TOP_SHAVE", scene_params.top_shave)));
      scene_params.top_shave_protect_prime = cfg.get_bool(
          "SCENE_TOP_SHAVE_PROTECT_PRIME", cfg.get_bool("TOP_SHAVE_PROTECT_PRIME", scene_params.top_shave_protect_prime));
      apply_scene_p1(scene_params);
      configure_foreground_watcher(cfg);
      load_game_overrides();
      apply_games_union();
      thermal_trend.configure(static_cast<int>(cfg.get_long("THERMAL_PREDICT_SEC", 15)),
                              cfg.get_double("THERMAL_PREDICT_MAX_C", 8.0),
                              cfg.get_double("THERMAL_LOAD_BIAS_C", 2.0),
                              cfg.get_double("THERMAL_CHARGE_BIAS_C", 1.0));
      scene.configure(scene_params);
      scene.set_packages(load_scene_packages());   // 名单随 SIGHUP 一起生效
      scene.init_policies(policies);
      fas_ctrl.configure(build_fas_params(cfg_like));
      fas_ctrl.set_policy_tops(daily_map);
      fas_ctrl.init_policies(policies);

      // 频率接管参数随 SIGHUP 生效；关掉时立刻把窗口收回系统
      {
        TakeoverParams tp = freq_takeover.params();
        const std::string lm = cfg.get_str("LIMIT_MODE", "basic");
        const bool was = tp.enabled;
        const bool was_write_min = tp.write_min;
        tp.enabled = (lm == "scene" || lm == "takeover");
        tp.min_step_pct = cfg.get_long("TAKEOVER_MIN_STEP_PCT", tp.min_step_pct);
        tp.min_dwell_ms = cfg.get_long("TAKEOVER_MIN_DWELL_SEC", tp.min_dwell_ms / 1000) * 1000;
        tp.min_pct = cfg.get_long("TAKEOVER_MIN_PCT", tp.min_pct);
        tp.min_floor_only = cfg.get_bool("TAKEOVER_MIN_FLOOR_ONLY", tp.min_floor_only);
        tp.write_min = cfg.get_bool("TAKEOVER_WRITE_MIN", tp.write_min);
        takeover_load_min = cfg.get_bool("TAKEOVER_LOAD_MIN", takeover_load_min);
        freq_takeover.configure(tp);
        // 从「接管 min」切到「只接管 max」：只清账本，不动节点（min 交回系统自行管理）
        if (was && !tp.enabled) {
          restore_takeover_min();
          Logger::instance().info("频率接管已关闭：每簇 min 窗口已还原系统原值");
        } else if (was && tp.enabled && was_write_min && !tp.write_min) {
          restore_takeover_min();
          Logger::instance().info("频率接管已切为 max-only：每簇 min 窗口已还原系统原值");
        } else if (!was && tp.enabled) {
          freq_takeover.reset();
          Logger::instance().info("频率接管已开启：每簇 min/max 由引擎接管");
        }
      }

      // 状态机 / FAS 后端也跟随 SIGHUP：这些键原先只在构造时读，
      // WebUI 保存后只发 HUP，用户看到“已保存”但模式/宽限/后端没变。
      default_takeover = parse_game_takeover(cfg.get_str("GAME_TAKEOVER", "auto"));
      gsm.set_takeover(default_takeover);
      {
        long eg = cfg.get_long("GAME_EXIT_GRACE_SEC", 3) * 1000;
        long nf = cfg.get_long("FAS_NO_FRAME_TIMEOUT_SEC", 10) * 1000;
        if (eg < 0) eg = 0;
        if (nf < 0) nf = 0;
        default_exit_grace_ms = eg;
        gsm.set_exit_grace_ms(eg);
        gsm.set_no_frame_timeout_ms(nf);
      }
      {
        const std::string nb = cfg.get_str("FAS_BIN", fas_backend.bin_path());
        const std::string nr = powerd::resolve_mod_path(mod_dir, cfg.get_str("FAS_RUN_DIR", fas_backend.run_dir()));
        const bool nd = dry_run || cfg.get_bool("FAS_DRY_RUN", true);
        if (nb != fas_backend.bin_path() || nr != fas_backend.run_dir() ||
            nd != fas_backend.dry_run()) {
          fas_backend.reconfigure(nb, nr, nd);
          Logger::instance().info("FAS 后端已按配置重建：bin=" + nb + " run_dir=" + nr +
                                  (nd ? " (dry-run)" : ""));
        }
        if (nr != fas_fps.run_dir()) fas_fps.set_run_dir(nr);
      }
    }

    long t0 = now_ms();
    {
      static long last_kin_check_ms = 0;
      if (last_kin_check_ms == 0 || t0 - last_kin_check_ms >= 10000) {
        last_kin_check_ms = t0;
        if (is_kin_module_active()) {
          Logger::instance().warn("检测到已启用的 Kin 调度模块，为避免频率争写将退出并还原");
          if (daemon_mode) {
            DaemonState st;
            st.state = "conflict";
            daemon.publish(st);
          }
          g_stop.store(true);
          break;
        }
      }
    }
    round_util = 0.0;   // 非 FAS 态没有 util 观测，不要发布上一轮的陈旧值
    // 外部上报（App / 伴生守护）优先：能拿到 screen/charging 就不 fork dumpsys，
    // 这也是 AZenith「单写入方 + 伴生守护」思路在我们这套单进程架构里的落点。
    const AppStateFile app_state = read_app_state(mod_dir);
    const bool charging =
        app_state.charging >= 0 ? (app_state.charging == 1) : is_charging_now();
    // 熄屏/充电要放在前台探测之前：原来的顺序是「先探测（用上一轮的 g_screen_off），
    // 再更新熄屏状态」，亮屏后第一轮永远在用旧值（熄屏）跳过探测。
    g_screen_off =
        app_state.screen_off >= 0 ? (app_state.screen_off == 1) : screen_is_off_now(t0);
    // 熄屏宽限（对齐 AZenith 的 grace_period）：游戏态熄屏后先保留
    // SCREEN_OFF_GRACE_SEC 秒性能上限，避免锁屏/短按电源/接近传感器一抖，
    // 频率 3 秒内掉回日用档、亮屏再冲高 —— 一掉一冲就是一次可感知的卡顿。
    const long screen_off_grace_ms =
        std::max(0L, cfg.get_long("SCREEN_OFF_GRACE_SEC", 10) * 1000);
    const long game_bg_grace_ms =
        std::max(0L, cfg.get_long("GAME_BG_GRACE_SEC", 0) * 1000);
    static long screen_off_since = 0;
    if (g_screen_off) {
      if (screen_off_since == 0) screen_off_since = t0;
    } else {
      screen_off_since = 0;
    }
    const bool screen_grace = g_screen_off && screen_off_grace_ms > 0 &&
                              screen_off_since > 0 &&
                              (t0 - screen_off_since) < screen_off_grace_ms &&
                              gsm.state() != GameState::kNormal;
    // Phase-2 integration point: foreground package may be supplied by the
    // launcher/test harness through POWERD_FOREGROUND_PACKAGE.
    const char* fg_env = std::getenv("POWERD_FOREGROUND_PACKAGE");
    const char* fengchi_env = std::getenv("POWERD_FENGCHI_ACTIVE");
    // 统一来源：本进程直接检测一次 dumpsys window（原 fgd 已合并进来），
    // 写 run/app_fg 给 App / 脚本引擎读；不再有第二个前台守护进程。
    std::string foreground;
    if (fg_env) {
      foreground = fg_env;
    } else if (!g_screen_off) {
      static std::string last_fg;
      static long last_fg_ts = 0;
      static long last_probe_ts = 0;
      // 前台检测 v2：cpuset 快路径零 fork（几百微秒），FG_PROBE_MS 只是下限节流；
      // dumpsys 模式（显式开启）一次几百 ms，仍按旧的 1~2 秒跑。
      const bool use_dumpsys = fg_dumpsys_enabled(cfg);
      // 两套间隔：dumpsys 一次几百 ms（FG_PROBE_MS/FG_PROBE_GAME_MS），
      // cpuset 快路径零 fork（FG_CPUSET_PROBE_MS/FG_CPUSET_GAME_PROBE_MS）。
      const long fg_probe_ms = use_dumpsys
          ? std::max(200L, cfg.get_long("FG_PROBE_MS", 1000))
          : std::max(120L, cfg.get_long("FG_CPUSET_PROBE_MS", 300));
      const long fg_probe_game_ms = use_dumpsys
          ? std::max(fg_probe_ms, cfg.get_long("FG_PROBE_GAME_MS", 2000))
          : std::max(fg_probe_ms, cfg.get_long("FG_CPUSET_GAME_PROBE_MS", 600));
      long probe_interval =
          gsm.state() != GameState::kNormal ? fg_probe_game_ms : fg_probe_ms;
      // dumpsys 连续失败（ROM 限制/超时）：指数退避到 8s。
      // cpuset 模式没有这个失败面（读失败只是返回空），g_fg_fail_streak 恒 0。
      if (use_dumpsys && g_fg_fail_streak > 0) {
        const int shift = std::min(g_fg_fail_streak, 3);
        probe_interval *= (1 << shift);
        if (probe_interval > 8000) probe_interval = 8000;
      }
      std::string fg;
      if (g_probe_now.exchange(false) || t0 - last_probe_ts >= probe_interval) {
        last_probe_ts = t0;
        // Kin 优先级：无障碍 topapp.txt > run/app_state > cpuset > last_good。
        // app_state 只是兼容旧 App 的附加通道，不能盖过 Kin 的权威推送。
        {
          const long ok_before = g_fg_dump_ok_ms;
          // 游戏名单每次重载后重建一次集合（仅在前台探测时用，避免每拍构造）
          static std::set<std::string> game_set;
          static size_t game_set_sig = 0;
          size_t sig = games.size();
          for (const auto& g : games) sig = sig * 131 + std::hash<std::string>{}(g);
          if (sig != game_set_sig) {
            game_set.clear();
            for (const auto& g : games) game_set.insert(g);
            game_set_sig = sig;
          }
          fg = detect_foreground_v2(cfg, t0, probe_interval, game_set);
          if (use_dumpsys) {
            if (g_fg_dump_ok_ms == ok_before) {
              if (g_fg_fail_streak < 3) ++g_fg_fail_streak;
            } else {
              g_fg_fail_streak = 0;
            }
          }
        }
        if (fg.empty() && app_state.valid && app_state.sleeping == 0 &&
            !app_state.pkg.empty()) {
          fg = app_state.pkg;
          g_fg_fail_streak = 0;
          g_fg_src = "app_state";
          g_fg_last_good = fg;
          g_fg_last_good_ms = t0;
        }
      }
      if (!fg.empty()) {
        last_fg = fg;
        last_fg_ts = t0;
        foreground = fg;
        write_app_fg(mod_dir, fg, false);
      } else if (t0 - last_fg_ts <= 6000) {
        foreground = last_fg;   // 瞬时检测空结果，保留 6 秒防闪断
      } else {
        last_fg.clear();
      }
    }
    {
      static std::string logged_fg;
      if (foreground != logged_fg) {
        logged_fg = foreground;
        Logger::instance().info(
            "前台应用: " + (foreground.empty() ? std::string("(空)") : foreground) +
            " (src=" + g_fg_src + ")");
      }
    }
    // 焦点包名不是游戏时，再用两个兜底判据确认「游戏是不是还在」：
    //   a) 屏幕上还有游戏的可见窗口 —— 小窗/分屏/画中画把焦点抢走，但游戏窗口
    //      依然 isVisible=true（这类掉帧投诉的根因）
    //   b) 游戏进程还在后台跑（未被系统 cached），用来避免频繁切换时反复进出游戏态
    // 后台进程只用来「续命」不主动「开启」：否则 com.oplus.games 这类常驻的
    // 游戏中心会让状态永远卡在游戏态。
    // 焦点包名不是游戏时，再用两个兜底判据确认「游戏是不是还在」：
    //   a) 游戏进程还活着且没被 cached —— 小窗/分屏下游戏进程 oom_score_adj 仍是
    //      「可见」级别（~100~200），退到后台才会掉到 cached（900）。
    //      这条是主力：读 /proc 很便宜，每天都跑也不心疼。
    //   b) 屏幕上确实有游戏的可见窗口 —— 只在 (a) 没命中但当前仍在游戏态时兜底，
    //      避免个别 ROM 的 oom 策略差异把游戏态误判成退出。
    // 只把兜底结果喂给状态机；scene 仍看真实前台，避免场景判定被游戏包名污染。
    bool game_seen = gsm.is_game_package(foreground);
    std::string game_foreground = foreground;
    // 熄屏宽限内沿用上一帧的游戏包名：熄屏时不做 dumpsys，foreground 必然为空，
    // 不补这一句状态机会在 GAME_EXIT_GRACE_SEC 后判定退出游戏、把上限收回日用档。
    if (!game_seen && screen_grace && !gsm.package().empty()) {
      game_foreground = gsm.package();
      game_seen = true;
    }
    // 后台续命的时限：最后一次「焦点真的在游戏上」之后最多续 GAME_BG_GRACE_SEC 秒。
    // 0 = 不限（保持旧行为）；设 30 就是 AZenith dropforeground 的语义，
    // 防止游戏挂后台（还有前台服务/没被 cached）时把整机永久锁在游戏档。
    static long last_game_fg_ms = 0;
    if (gsm.is_game_package(foreground)) last_game_fg_ms = t0;
    const bool bg_grace_ok = game_bg_grace_ms <= 0 || last_game_fg_ms == 0 ||
                             (t0 - last_game_fg_ms) <= game_bg_grace_ms;
    if (!game_seen && game_keep_bg_cur && !g_screen_off && bg_grace_ok) {
      // 游戏在前台/小窗/后台都算：只要进程还活着且没被系统 cached
      const std::string bg = detect_bg_game_pkg(gsm.games(), game_bg_ignore, game_bg_oom_max);
      if (!bg.empty()) {
        game_foreground = bg;
        game_seen = true;
      }
    }
    if (!game_seen && game_keep_visible && gsm.state() != GameState::kNormal && !g_screen_off &&
        fg_dumpsys_enabled(cfg)) {
      // 兜底：个别 ROM 的 oom 策略把「小窗里的游戏」也算感知级，用可见窗口再确认一次
      static long vis_check_ts = 0;
      static std::string vis_hit;
      if (t0 - vis_check_ts > 1000) {          // dumpsys window windows 较慢，限流
        vis_check_ts = t0;
        vis_hit = detect_visible_game_pkg(gsm.games());
      }
      if (!vis_hit.empty() && gsm.is_game_package(vis_hit)) {
        game_foreground = vis_hit;
        game_seen = true;
      }
    }
    // 作用域（Scene limiters_in_apps / games）+ 负载反馈（动态收紧）
    scene.set_in_game(gsm.state() != GameState::kNormal);
    {
      const int stat_method = static_cast<int>(cfg.get_long("SCENE_STAT_METHOD", 1));
      const CpuUtilSampler* load_src = &sampler;
      if (stat_method == 1) {
        if (scene_stat.sample(proc_stat_path)) load_src = &scene_stat;
      } else if (stat_method == 2) {
        if (scene_sched.sample(schedstat_path)) load_src = &scene_sched;
      }
      scene.update_load(*load_src, t0);
    }
    // 仅当游戏本身只在小窗时保留 game_foreground（解锁语义），只暂停本模块 FAS
    const bool game_only_freeform =
        cfg.get_bool("FG_FREEFORM_GUARD", true) && fg_dumpsys_enabled(cfg) &&
        !game_foreground.empty() &&
        g_fg_watcher.result().is_pkg_only_freeform(game_foreground);
    scene.observe(foreground, t0);
    // 风驰检测必须每轮做（进程扫描有缓存），而不是只在入场那一帧：
    //  - GameStateMachine 的 auto 分支要用真实检测结果，不能拿 POWERD_FENGCHI_ACTIVE
    //    这个测试环境变量；
    //  - 入场帧强制刷新一次，避免刚进游戏时缓存里还是“无风驰”，误启动第二个 fas-rs。
    const bool entering_game = game_seen && gsm.state() == GameState::kNormal;
    const bool fengchi_now = fengchi_env
                                 ? (std::string(fengchi_env) == "1")
                                 : fengchi_active_now(policies, cfg, t0, entering_game);
    gsm.update(game_foreground, fengchi_now, t0);
    // games.txt 热加载：改名单不用重启守护（与 v1.2.5 行为一致）
    static long games_mtime = 0;
    static long games_json_mtime = 0;
    static long games_check_ts = 0;
    if (g_games_reload.exchange(false)) {
      // inotify 已确认文件变了：绕过 5 秒节流，立刻重读
      games_mtime = 0;
      games_json_mtime = 0;
      games_check_ts = 0;
    }
    if (t0 - games_check_ts > 5000) {
      games_check_ts = t0;
      struct stat gst {};
      struct stat jst {};
      const std::string gp = powerd::resolve_mod_path(mod_dir, cfg.get_str("GAMES_FILE", "games.txt"));
      const std::string gj = mod_dir + "/games.json";
      long gm = 0, jm = 0;
      if (::stat(gp.c_str(), &gst) == 0) gm = static_cast<long>(gst.st_mtime);
      if (::stat(gj.c_str(), &jst) == 0) jm = static_cast<long>(jst.st_mtime);
      if (gm != games_mtime || jm != games_json_mtime) {
        games_mtime = gm;
        games_json_mtime = jm;
        games = read_games_file(gp);
        load_game_overrides();
        apply_games_union();
        Logger::instance().info("游戏名单已重新加载：" + std::to_string(games.size()) + " 项");
      }
    }

    const GameState state = gsm.state();
    const bool game_active = state != GameState::kNormal;
    const bool fas_active = state == GameState::kGameFas;

    // 关键簇：FAS 最热线程（游戏主线程）当前落在哪个 policy。SIGHUP 后开关随之生效。
    fas_lock_minmax = cfg.get_bool("FAS_LOCK_MIN_MAX", fas_lock_minmax);
    std::string crit_policy;
    if (fas_active && fas_lock_minmax) {
      const int hot_cpu = fas_util.hottest_cpu();
      if (hot_cpu >= 0) {
        for (const auto& p : policies) {
          bool hit = false;
          for (int c : p.cpus) {
            if (c == hot_cpu) { hit = true; break; }
          }
          if (hit) { crit_policy = p.name; break; }
        }
      }
    }
    // 只有"确认换了关键簇"或"离开 FAS 态"才解锁：最热线程暂时读不到时不要抖
    if (fas_active && !crit_policy.empty() && crit_policy != min_locked_policy) {
      unlock_min_lock();
    }
    if (!fas_active && !min_locked_policy.empty()) unlock_min_lock();

    // ── 深度睡眠：只在"熄屏满 60 秒 + 未充电 + 非游戏"时拉起，亮屏/充电立刻停 ──
    // 不再常驻：守护进程本身按需 fork，退出时自己 unforce + 撤白名单。
    static long ds_off_since = 0;
    static long ds_last_spawn = 0;
    static pid_t ds_pid = 0;
    static long ds_cfg_ts = 0;
    static bool ds_enabled = true;
    if (t0 - ds_cfg_ts > 10000) {
      ds_cfg_ts = t0;
      const std::string dsc = read_text_file(mod_dir + "/dsleep.conf", "");
      if (!dsc.empty()) {
        const auto pos = dsc.find("enable");
        if (pos != std::string::npos) {
          const auto eq = dsc.find('=', pos);
          if (eq != std::string::npos) {
            std::string v = dsc.substr(eq + 1, 3);
            ds_enabled = (v.find('1') != std::string::npos);
          }
        }
      }
    }
    if (ds_pid > 0) {
      int st_child = 0;
      if (waitpid(ds_pid, &st_child, WNOHANG) == ds_pid) ds_pid = 0;   // 自己退出了
    }
    // 熄屏宽限内不启用 SCENE_STATIC_PCT：宽限的意义就是「熄屏这几秒仍按性能档跑」，
    // 再叠一层息屏上限等于没宽限。
    scene.set_screen_off(g_screen_off && !screen_grace);
    const bool ds_should = ds_enabled && g_screen_off && !charging && !game_active;
    if (!ds_should) {
      ds_off_since = 0;
      if (ds_pid > 0) {
        kill(ds_pid, SIGTERM);
        for (int i = 0; i < 80 && ds_pid > 0; ++i) {
          usleep(100000);
          int st_child = 0;
          if (waitpid(ds_pid, &st_child, WNOHANG) == ds_pid) ds_pid = 0;
        }
        if (ds_pid > 0) {
          kill(ds_pid, SIGKILL);
          int st_child = 0;
          waitpid(ds_pid, &st_child, WNOHANG);
          ds_pid = 0;
        }
        // 兜底：子进程若被强杀来不及还原，这里补一次 unforce
        if (!dry_run) {
          const int rc = std::system("/system/bin/dumpsys deviceidle unforce >/dev/null 2>&1");
          (void)rc;
        }
        Logger::instance().info("深度睡眠守护已停止（亮屏/充电/进游戏）");
      }
    } else {
      if (ds_off_since == 0) ds_off_since = t0;
      // 冷却：脚本若不是正常常驻（比如被 disable 挡掉）就不要每轮重启
      if (ds_pid == 0 && (t0 - ds_off_since) >= 60000 && (t0 - ds_last_spawn) > 60000) {
        const std::string script = mod_dir + "/deep_sleep.sh";
        if (access(script.c_str(), R_OK) == 0 && !dry_run) {
          const pid_t p = fork();
          if (p == 0) {
            setenv("DS_ARMED", "1", 1);           // 已经熄屏 60 秒，直接收口
            execl("/system/bin/sh", "sh", script.c_str(), (char*)nullptr);
            _exit(127);
          }
          if (p > 0) {
            ds_pid = p;
            ds_last_spawn = t0;
            Logger::instance().info("熄屏满 60 秒：已启动深度睡眠守护 pid=" + std::to_string(p));
          }
        }
      }
    }

    foreground_snapshot = foreground;
    // 进游戏的第一时间就解锁 CPU/GPU 到硬件最高频（不论 auto/system/fas）：
    // 1.2.3 的语义是"接管方（系统调度 / FAS）先拿到满频，再自己往下调"，
    // 所以这里不看 takeover 类型，先写满，再交给后续规划。
    static bool prev_game = false;
    static bool gpu_unlock_pending = false;
    static int gpu_unlock_retries = 0;
    // 游戏态是否已交给外部接管方（系统调度 / 外部 fas-rs / 风驰）。
    // 必须每轮重算：入场那一帧 gsm 的状态一定是 kGameEnter，不可能等于 kGameSystem；
    // 只在入场赋值会让 system 接管整局都不生效，planner 每轮把 max 顶回硬件最高。
    // 只有本模块自己的 FAS 控制器（FAS_CONTROL_ENABLED=1 且 kGameFas）才继续规划。
    const bool module_fas_owns = fas_active && fas_ctrl.params().enabled;
    // 风驰/外部接管优先：即使本模块 FAS 打开，检测到风驰也停止规划。
    const bool game_handed_over =
        game_active &&
        (fengchi_now || state == GameState::kGameSystem ||
         (state == GameState::kGameFas && !module_fas_owns));
    if (game_active && !prev_game) {
      // 逐游戏覆盖：只在入场时应用，退出时回落到全局默认。
      const auto oit = game_overrides.find(gsm.package());
      if (oit != game_overrides.end()) {
        const powerd::GameOverride& ov = oit->second;
        std::string applied;
        if (ov.exit_grace_sec >= 0) {
          gsm.set_exit_grace_ms(ov.exit_grace_sec * 1000);
          applied += " grace=" + std::to_string(ov.exit_grace_sec) + "s";
        }
        if (ov.keep_bg >= 0) {
          game_keep_bg_cur = ov.keep_bg != 0;
          applied += std::string(" keep_bg=") + (game_keep_bg_cur ? "1" : "0");
        }
        if (!ov.takeover.empty()) {
          gsm.set_takeover(parse_game_takeover(ov.takeover));
          applied += " takeover=" + ov.takeover;
        }
        Logger::instance().info("games.json 覆盖 " + gsm.package() + ":" + applied);
      }
      int unlocked = 0;
      for (auto& p : policies) {
        if (p.hardware_max > 0 &&
            exec_.write_max_freq(p.name, p.hardware_max, p.current_max)) {
          p.current_max = p.hardware_max;
          unlocked++;
        }
      }
      bool gpu_unlocked_ok = false;
      if (gpu.valid && gpu.hardware_max > 0) {
        const long cur_hz = read_gpu_max_hz(gpu);
        gpu_unlocked_ok = (cur_hz > 0 && cur_hz == gpu.hardware_max) ||
                          gpu_exec.apply(gpu.hardware_max, cur_hz);
        gpu_unlock_pending = !gpu_unlocked_ok;
        gpu_unlock_retries = 0;
      }
      Logger::instance().info("进入游戏态：" + gsm.package() + " · 已解锁 " +
                              std::to_string(unlocked) + " 个 CPU policy 到硬件最高频" +
                              (gpu.valid ? (gpu_unlocked_ok ? "，GPU 上限已放开" : "，GPU 上限解锁失败（将重试）") : ""));
      // 节点放权：把 CPU/GPU/调速器节点写权限交给系统（perfd/fpsgo/ged 才能真正接管）
      if (!dry_run) {
        int loosed = 0;
        for (const auto& p : policies) {
          for (const char* n : {"/scaling_max_freq", "/scaling_min_freq", "/scaling_governor"}) {
            if (loosen_node_perm(p.base_path + n, &game_perms)) ++loosed;
          }
        }
        if (gpu.valid) {
          for (const std::string& n : {gpu.max_path, gpu.min_path, gpu.base_path + "/min_gpuclk",
                                       gpu.base_path + "/max_pwrlevel",
                                       gpu.base_path + "/min_pwrlevel"}) {
            if (!n.empty() && loosen_node_perm(n, &game_perms)) ++loosed;
          }
        }
        if (loosed > 0) {
          save_perm_journal(perm_journal, game_perms);
          Logger::instance().info("游戏放权：已把 " + std::to_string(loosed) +
                                  " 个 CPU/GPU/调速器节点权限交给系统（0666，退出收回）");
        }
      }

      // 调速器：检测风驰（hmbird / scx / fas-rs）。
      //   是风驰 → 完全不碰，让它自己接管；
      //   不是风驰 → 恢复平台默认（骁龙 walt / 天玑 sug·sugov）。
      if (fengchi_now) {
        std::string cur;
        for (const auto& p : policies) {
          const std::string g = read_text_file(p.base_path + "/scaling_governor", "");
          if (g.empty()) continue;
          if (!cur.empty()) cur += ", ";
          cur += p.name + "=" + g;
        }
        Logger::instance().info("检测到风驰接管，调速器保持不动（" + (cur.empty() ? "读取失败" : cur) + "）");
      } else {
        int gov_restored = 0;
        for (const auto& p : policies) {
          const std::string node = p.base_path + "/scaling_governor";
          const std::string cur = read_text_file(node, "");
          if (cur.empty()) continue;
          const std::string want = platform_default_gov(p.base_path);
          if (want.empty() || cur == want) continue;
          int werr = 0;
          if (write_sysfs_node(node, want, &werr)) {
            gov_restored++;
            Logger::instance().info("未检测到风驰：调速器恢复平台默认 " + p.name + " " + cur + " -> " + want);
          }
        }
        if (gov_restored == 0) {
          Logger::instance().info("未检测到风驰：调速器已是平台默认，无需修改");
        }
      }

      // handover 已在循环开头按本轮 state 算好（见 game_handed_over 声明处）。
    } else if (!game_active && prev_game) {
      // 逐游戏覆盖回落：退出时恢复全局默认，避免上一个游戏的设置泄漏到下一个
      gsm.set_exit_grace_ms(default_exit_grace_ms);
      gsm.set_takeover(default_takeover);
      game_keep_bg_cur = game_keep_bg;
      if (!dry_run && !game_perms.empty()) {
        restore_perm_journal(perm_journal);
        game_perms.clear();
      }
      // 退出游戏：把调速器恢复成配置里的日用调速器（空=不干预，保持当前值）
      if (!dry_run && !want_gov.empty()) {
        int back = 0;
        for (const auto& p : policies) {
          const std::string node = p.base_path + "/scaling_governor";
          const std::string cur = read_text_file(node, "");
          if (cur.empty() || cur == want_gov) continue;
          int werr = 0;
          if (write_sysfs_node(node, want_gov, &werr)) {
            ++back;
            Logger::instance().info("离开游戏态：调速器恢复配置值 " + p.name + " " + cur + " -> " + want_gov);
          }
        }
        if (back == 0) {
          Logger::instance().info("离开游戏态：调速器已是配置值（" + want_gov + "）");
        }
      }
      unlock_min_lock();
      Logger::instance().info("离开游戏态：恢复日用封顶");
    }
    prev_game = game_active;

    // 游戏态：max 已经在上面的入场块里解锁到硬件最高，现在再还原 AUX/接管的 min。
    // 顺序反了（先还原 min）会因 orig min > 当前 max 被内核拒绝，厂商下限就丢了。
    if (game_active) {
      restore_aux_min();
      if (freq_takeover.enabled()) restore_takeover_min();
    }

    aux.set_suspended(game_active);
    fas_ctrl.set_suspended(!fas_active || game_only_freeform);
    if (!sampler.sample(proc_stat_path)) {
      // Android SELinux/容器策略可能拒绝 /proc/stat；不要把失败采样当作 0% 负载。
      Logger::instance().log_throttled(LogLevel::kWarn, "sampler_fail", 60000,
                                      "采样失败，跳过本轮（检查 POWERD_PROC_STAT 权限/SELinux）");
    }

    // 中间/性能簇 = 非 prime 的最高频簇（2 簇机型就是 M 簇）
    static std::string mid_policy;
    static bool mid_ready = false;
    if (!mid_ready) {
      mid_ready = true;
      std::vector<const CpuPolicy*> order;
      for (const auto& p : policies) {
        if (p.hardware_max > 0) order.push_back(&p);
      }
      std::sort(order.begin(), order.end(), [](const CpuPolicy* a, const CpuPolicy* b) {
        return a->hardware_max < b->hardware_max;
      });
      if (!order.empty()) {
        mid_policy = (order.size() >= 2 ? order[order.size() - 2] : order[0])->name;
      }
    }

    // 温度每轮只读一次（thermal 目录十几~几十个节点，别重复扫）
    const bool need_temp = ap.temp_c > 0 || fas_ctrl.temp_threshold_c() > 0 || smart.enabled();
    const int cpu_temp_c = need_temp ? read_cpu_temp_c() : 0;
    round_cpu_temp = cpu_temp_c;
    round_batt_temp = read_batt_temp_c();
    SmartDecision smart_dec;
    if (smart.enabled()) {
      int load = sampler.total_load();
      if (load < 0) load = 0;
      int gpu_load = -1;
      if (gpu.valid && !gpu.cur_path.empty() && gpu.hardware_max > 0) {
        const long cur = powerd::read_long_file(gpu.cur_path, 0);
        if (cur > 0) gpu_load = static_cast<int>(cur * 100 / gpu.hardware_max);
      }
      smart_dec = smart.tick(load, gpu_load, cpu_temp_c, !g_screen_off, game_seen,
                             !foreground.empty() && !game_seen, t0);
    }
    // 预测温度只在「要用来做温控判断」时有意义；读不到温度时 update() 会自己复位。
    const int cpu_temp_eff =
        ap.temp_c > 0 || fas_ctrl.temp_threshold_c() > 0
            ? thermal_trend.update(cpu_temp_c, sampler.total_load(), charging, t0)
            : 0;

    // 自适应甜点：喂一条观察并到点结算（只在开关打开时）
    if (band_cal_on && !mid_policy.empty()) {
      static long band_last_ms = 0;
      for (const auto& p : policies) {
        if (p.name != mid_policy) continue;
        const long cur = powerd::read_long_file(p.base_path + "/scaling_cur_freq", 0);
        const long dt = band_last_ms > 0 ? (t0 - band_last_ms) : 0;
        // 用 BandCalibrator 自己的阈值：configure() 里已经钳过一遍，
        // 这里再从 cfg 读会绕开钳制（两处对不上时热判定与学到的值不一致）。
        const bool hot = cpu_temp_c > 0 && cpu_temp_c >= band_cal.hot_temp_c();
        band_cal.observe(0, cur, p.hardware_max, hot, dt);
        band_last_ms = t0;
        break;
      }
      if (band_cal.tick(t0) && !dry_run) band_cal.save_to(band_cal_file);
    }

    aux.tick(sampler, t0, ap.temp_c > 0 ? cpu_temp_eff : 0);
    const bool fps_valid = fas_fps.refresh();
    const double fps = fps_valid ? fas_fps.fps() : 0.0;
    round_fps = fps;
    // FAS 态只运行 FAS SceneLikeController；AUX 已暂停且不进入 planner。
    if (fas_active) {
      // 温度：FAS 闭环的温控项需要真实温度（旧实现只把温度喂给 AUX，
      // FAS 的 thermal offset 永远是 0，等于温控整条失效）
      const double fas_temp = fas_ctrl.temp_threshold_c() > 0 ? cpu_temp_eff : 0;

      // 目标进程 pid：切前台或每 5 s 重解析（游戏重启会换 pid）
      static long util_pid_ts = 0;
      const std::string util_pkg = gsm.package().empty() ? foreground : gsm.package();
      if (!util_pkg.empty() && (util_pkg != fas_util_pkg || t0 - util_pid_ts > 5000)) {
        util_pid_ts = t0;
        const int app_pid = powerd::find_app_pid(util_pkg);
        if (app_pid > 0) {
          fas_util.set_pid(app_pid);
          fas_util_pkg = util_pkg;
        }
      }
      const double util = fas_util.update(t0);
      round_util = util;

      // 实测频率：util 门限按"当前真实频率 × util / 0.5"反推上限
      std::map<std::string, long> cur_freqs;
      for (const auto& p : policies) {
        const long f = powerd::read_long_file(p.base_path + "/scaling_cur_freq", 0);
        if (f > 0) cur_freqs[p.name] = f;
      }
      fas_ctrl.set_current_freqs(cur_freqs);

      // 帧戳：fas-rs 写了 last_frame_ms 才能分辨"没有新帧"（卡顿/切后台）
      fas_ctrl.tick(sampler, t0, fps, fas_temp, util, fas_fps.last_frame_ms());
    } else if (was_fas_active) {
      // 退出游戏态：FAS 控制器复位到硬件最大，避免残留档位继续限频。
      fas_ctrl.reset_to_hardware_max();
    }
    was_fas_active = fas_active;

    std::map<std::string, long> control_map;
    std::map<std::string, long> aux_min_map;   // P5：AUX 动态下限
    // profile 里的每簇下限（只抬不压）：XL 不让掉进低效低频段
    std::map<std::string, long> floor_map;
    if (fas_active) {
      // 只有 FAS 控制真正启用时才用它的目标。
      // 旧代码无条件取 targets()：FAS_CONTROL_ENABLED=0 时 tick() 根本不跑，
      // targets() 返回的是 init 时的 cap_index（= CPU_PCT_* 日用封顶），
      // 于是「进游戏先解锁到硬件最高」下一秒就被 planner 压回 60% ——
      // 用户看到的就是「打开游戏放不开频率」。
      if (fas_ctrl.params().enabled) {
        const bool fps_obs = fps_valid && fps > 0.0;
        for (const auto& t : fas_ctrl.targets()) {
          // 刚进游戏还没有 fps 观测时先给硬件最高（0 = 交给 game_cap 兜底），
          // 别让初始档位在首秒就压住频率。
          control_map[t.policy] = fps_obs ? t.target_max : 0;
        }
      }
    } else {
      for (const auto& t : aux.targets()) {
        control_map[t.policy] = t.target_max;
        if (t.target_min > 0) aux_min_map[t.policy] = t.target_min;
      }
      // profile 的 floor 取"上限不高于本轮 max"的那个值，避免把 min 顶到 max 之上
      {
        // 簇排名（按 hw max 升序）用于 [cluster.*] 的百分比下限
        std::vector<const CpuPolicy*> order;
        for (const auto& p : policies) {
          if (p.hardware_max > 0) order.push_back(&p);
        }
        std::sort(order.begin(), order.end(),
                  [](const CpuPolicy* a, const CpuPolicy* b) {
                    return a->hardware_max < b->hardware_max;
                  });
        const int total = static_cast<int>(order.size());
        for (int i = 0; i < total; ++i) {
          const CpuPolicy& p = *order[i];
          long fl = 0;
          if (const PolicyProfile* pp = soc_prof.policy(p.name); pp != nullptr) fl = pp->floor;
          if (const ClusterBand* band = band_for(soc_prof, i, total);
              band != nullptr && band->floor_pct > 0) {
            const int pct = std::max(1, std::min(100, band->floor_pct));
            const long v = p.hardware_max * pct / 100;
            if (v > fl) fl = v;
          }
          if (fl <= 0) continue;
          const auto ti = control_map.find(p.name);
          const long cap = (ti == control_map.end()) ? p.hardware_max : ti->second;
          if (cap > 0 && fl > cap) fl = cap;
          if (fl > 0) floor_map[p.name] = fl;
        }
      }
    }
    std::map<std::string, long> scene_map;
    if (state == GameState::kNormal && scene.active()) {
      for (const auto& c : scene.caps()) if (c.active && c.cap > 0) scene_map[c.policy] = c.cap;
    }
    std::map<std::string, int> smart_tier;
    if (smart.enabled() && !game_active) {
      std::vector<const CpuPolicy*> ordered;
      for (const auto& p : policies) if (p.hardware_max > 0) ordered.push_back(&p);
      std::sort(ordered.begin(), ordered.end(), [](const CpuPolicy* a, const CpuPolicy* b) {
        return a->hardware_max < b->hardware_max;
      });
      const int n = static_cast<int>(ordered.size());
      for (int i = 0; i < n; ++i) {
        int tier = 0;
        if (n <= 2) tier = (i == n - 1) ? 3 : 0;
        else if (i == n - 1) tier = 3;
        else if (i == n - 2) tier = 2;
        else if (i == 0) tier = 0;
        else tier = 1;
        smart_tier[ordered[i]->name] = tier;
      }
    }
    std::vector<PolicyPlan> inputs;
    inputs.reserve(policies.size());
    long cap_pct = cfg.get_long("FAS_GAME_CAP_PCT", 100);
    if (cap_pct < 1) cap_pct = 1;
    if (cap_pct > 100) cap_pct = 100;
    // 每个已发现 policy 都必须进入统一计划；不能只遍历 AUX targets，
    // 否则 AUX disabled/频率表缺失时会遗漏 policy。
    for (auto& p : policies) {
      PolicyPlan pp;
      pp.policy = p.name;
      pp.hardware_max = p.hardware_max;
      pp.hardware_min = p.hardware_min;
      auto ti = control_map.find(p.name);
      // 游戏态（AUX 已暂停）下 AUX 完全不参与，避免 stale floor 误压；
      // game_fas 由 FAS SceneLikeController 的目标作为 game cap。
      auto di = daily_map.find(p.name);
      pp.daily_cap = di == daily_map.end() ? 0 : di->second;
      // 自适应甜点：中间/性能簇（非 prime 的最高频簇）的日用封顶按学到的百分比收口
      if (band_cal_on && !mid_policy.empty() && p.name == mid_policy && p.hardware_max > 0) {
        const long cap = p.hardware_max * band_cal.soft_pct() / 100;
        if (cap > 0 && (pp.daily_cap == 0 || cap < pp.daily_cap)) pp.daily_cap = cap;
      }
      // AUX 没有输出（关闭或未初始化）时不参与约束；
      // 用 p.current_max 兜底会把上一轮的残留上限继续锁死。
      pp.aux_cap = game_active ? 0 : (ti == control_map.end() ? 0 : ti->second);
      // kGameFas 的游戏上限：FAS 目标受 FAS_GAME_CAP_PCT 再封一次顶；
      // 还没有 fps 观测时 control_map 里是 0 —— 此时必须给 0（build_plan 视为
      // “不额外收紧”= 硬件最高），不能回退到 FAS_GAME_CAP_PCT，否则首秒又被压住。
      long game_cap = 0;
      if (fas_active && ti != control_map.end() && ti->second > 0) {
        game_cap = ti->second;
        if (cap_pct < 100) {
          const long pct_cap = pp.hardware_max * cap_pct / 100;
          if (pct_cap > 0 && pct_cap < game_cap) game_cap = pct_cap;
        }
      }
      pp.game_cap = game_cap;
      auto si = scene_map.find(p.name);
      pp.scene_cap = si == scene_map.end() ? 0 : si->second;
      PolicyPlan input = make_policy_plan(pp.policy, pp.hardware_max, pp.aux_cap,
                                          pp.game_cap, pp.scene_cap, state);
      // build_plan 不携带日用封顶与硬件最小频率，这里补齐（planner 依赖它们）
      input.daily_cap = pp.daily_cap;
      input.hardware_min = pp.hardware_min;
      if (smart.enabled() && !game_active) {
        const int tier = smart_tier.count(p.name) ? smart_tier[p.name] : 3;
        long cap = p.hardware_max * smart_dec.cpu_pct[tier] / 100;
        if (!p.freqs.empty() && cap > 0) {
          long snapped = 0;
          for (long f : p.freqs) if (f <= cap) { snapped = f; break; }
          if (snapped > 0) cap = snapped;
        }
        input.daily_cap = cap;
        input.aux_cap = 0;
        input.scene_cap = 0;
        input.final_max = cap;
      }
      inputs.push_back(input);
    }

    if (game_active && gpu.valid && gpu_unlock_pending) {
      const long cur_hz = read_gpu_max_hz(gpu);
      const bool ok = (cur_hz > 0 && cur_hz == gpu.hardware_max) ||
                      gpu_exec.apply(gpu.hardware_max, cur_hz);
      if (ok) {
        gpu_unlock_pending = false;
        gpu_unlock_retries = 0;
        Logger::instance().info("GPU 上限已放开");
      } else {
        ++gpu_unlock_retries;
        if (gpu_unlock_retries >= 5) {
          gpu_unlock_pending = false;
          Logger::instance().warn("GPU 上限解锁失败（已重试 5 次）");
        }
      }
    }
    if (!game_active) {
      gpu_unlock_pending = false;
      gpu_unlock_retries = 0;
    }

    // GPU 目标：常态 = GPU_PCT 封顶；游戏态 = 硬件最高频（解锁，与 CPU 一致）。
    // 不控制调速器：整个游戏态不写 scaling_governor，交回系统调度器决定。
    if (gpu.valid && !game_handed_over) {
      // 「只压不抬」（8E5 限频模块 v1.2.5 的教训）：厂商热管理会压低 GPU 上限，
      // 我们每轮再抬回去等于长期抵消热保护。所以：
      //   * 常态只往低压：当前值已经 <= 目标就什么都不做；
      //   * 游戏态不再每轮写硬件上限（那是解锁型行为，会把热降频一次次数掉）。
      const long gpu_target = game_active ? gpu.hardware_max
          : (smart.enabled() ? gpu_cap_for_pct(gpu, smart_dec.gpu_pct) : gpu_cap);
      const bool gpu_ceil_only = cfg.get_bool("GPU_CEIL_ONLY", true);
      // 「只压不抬」只针对**厂商改节点**（热管理压低后不要每轮顶回去）。
      // 用户把 GPU_PCT 往上调时属于配置变更，必须写回去，否则用户会看到
      // 「改了百分比没反应」（实测：38%→50% 时上限还停在 422MHz）。
      static long gpu_last_cfg = 0;
      const bool cfg_changed = gpu_last_cfg != 0 && gpu_target != 0 && gpu_target != gpu_last_cfg;
      if (gpu_target > 0 && !(gpu_ceil_only && game_active)) {
        const long cur_gpu = read_gpu_max_hz(gpu);
        // cur_gpu==0 表示节点读不回来：旧写法每轮都会 apply（2s 一次写放大）。
        // 保留恢复能力，但限制到 60s 一次。
        static long gpu_unknown_retry_ms = 0;
        const bool unknown_retry =
            cur_gpu == 0 &&
            (gpu_unknown_retry_ms == 0 || t0 - gpu_unknown_retry_ms >= 60000);
        const bool need =
            cfg_changed ||
            gpu_exec.pwrlevel_needs(gpu_target) ||
            (cur_gpu > 0 ? (gpu_ceil_only ? (cur_gpu > gpu_target) : (cur_gpu != gpu_target))
                         : unknown_retry);
        if (need) {
          gpu_exec.apply(gpu_target, cur_gpu);
          if (cur_gpu == 0) gpu_unknown_retry_ms = t0;
        }
        if (cfg_changed) {
          Logger::instance().info("GPU 上限按新配置写入 " + std::to_string(gpu_target / 1000000) +
                                  "MHz（原 " + std::to_string(gpu_last_cfg / 1000000) + "MHz）");
        }
        gpu_last_cfg = gpu_target;
      }
      // 下限巡检只在常态跑：游戏态要把 GPU 完全交给系统，不跟它抢
      if (!game_active && gpu_boost_control) {
        gpu_min_patrol.tick(gpu, t0);
      }
    }
    if (game_active && gpu_boost_control) gpu_min_patrol.reset();   // 进游戏退出退避

    std::vector<PolicyPlan> plans;
    if (game_handed_over) {
      // 游戏态已经解锁 + 放权：不再每轮把 max 顶回硬件满频，
      // 否则会和系统/风驰打架（它们压下来的值会被我们写回去）。
      inputs.clear();
    }
    // 频率接管只在非游戏态跑：游戏态的 min 归 FAS 的关键簇锁，两边抢会互相覆盖。
    const bool takeover_active = freq_takeover.enabled() && !game_active && !dry_run;
    // 每簇平滑负载（AUX 算出来的 0~100）：接管模式用它让窗口下限跟着负载爬，
    // 而不是固定在「上限×固定比例」——后者本质还是静态窗口，只是两头都被限住。
    std::map<std::string, int> load_map;
    if (takeover_active) {
      for (const auto& st : aux.states()) load_map[st.policy] = st.smooth_load;
    }
    if (!inputs.empty() && planner.plan(inputs, &plans)) {
      for (const auto& pl : plans) {
        // 巡检：每轮重读节点真实值，而不是用 p.current_max 缓存。
        // 否则厂商 perfd / fpsgo 把 scaling_max_freq 抬回去后我们永远不知道，
        // 限频会被静默架空（v1.2.5 的 patrol_cpu_caps 就是干这个的）。
        long cur = p_current_max_live(policies, pl.policy, cpufreq_root);
        const bool is_crit = !crit_policy.empty() && pl.policy == crit_policy;

        // ── 频率接管（LIMIT_MODE=scene）：每簇 min 与 max 都归引擎 ──
        // 窗口 = [下限, 上限]：下限取 profile 每簇下限 / AUX 动态下限 / TAKEOVER_MIN_PCT
        // 的最大值；上限取收敛链的最终值。只压自己写过的 min，厂商 boost 不碰。
        if (takeover_active) {
          long hw_min = 0, hw_max = 0;
          for (const auto& p : policies) {
            if (p.name != pl.policy) continue;
            hw_min = p.hardware_min;
            if (hw_min <= 0 && !p.freqs.empty()) hw_min = p.freqs.back();
            hw_max = p.hardware_max;
            break;
          }
          TakeoverRequest req;
          req.policy = pl.policy;
          req.target_max = pl.final_max;
          req.hw_min = hw_min;
          req.hw_max = hw_max;
          req.cur_min = read_long_file(scaling_min_freq_path(pl.policy, cpufreq_root), 0);
          req.cur_max = cur;
          req.gov_unsafe = policy_gov_unsafe(pl.policy);
          req.now_ms = t0;
          const auto mi = aux_min_map.find(pl.policy);
          if (mi != aux_min_map.end()) req.target_min = mi->second;
          const auto fi = floor_map.find(pl.policy);
          if (fi != floor_map.end()) req.floor_min = fi->second;
          // 负载驱动下限：min = 地板 + (上限 − 地板) × 负载%
          if (takeover_load_min) {
            const auto li = load_map.find(pl.policy);
            const long load = li == load_map.end() ? 0 : (li->second < 0 ? 0 : (li->second > 100 ? 100 : li->second));
            long floor_v = req.floor_min > 0 ? req.floor_min : hw_min;
            if (floor_v > req.target_max) floor_v = req.target_max;
            const long span = req.target_max - floor_v;
            if (span > 0 && load > 0) {
              const long lm = floor_v + span * load / 100;
              if (lm > req.target_min) req.target_min = lm;
            }
          }
          const TakeoverDecision dec = freq_takeover.decide(req);
          auto do_write_min = [&]() {
            if (dec.write_min && exec_.write_min_freq(pl.policy, dec.min, req.cur_min)) {
              auto& sv = takeover_min_saved[pl.policy];
              if (sv.first == 0 && req.cur_min > 0) sv.second = req.cur_min;   // 接管前的原值
              sv.first = dec.min;
              save_takeover_min();
            }
          };
          auto do_write_max = [&]() {
            if (dec.write_max && exec_.write_max_freq(pl.policy, dec.max, cur)) {
              for (auto& p : policies) if (p.name == pl.policy) p.current_max = dec.max;
            }
          };
          if (takeover_write_max_first(dec, req)) {
            do_write_max();
            do_write_min();
          } else {
            do_write_min();
            do_write_max();
          }
          static std::map<std::string, std::string> last_reason;
          if ((dec.write_min || dec.write_max) && last_reason[pl.policy] != dec.reason) {
            last_reason[pl.policy] = dec.reason;
            Logger::instance().info("频率接管 " + pl.policy + " 窗口 [" +
                                    std::to_string(dec.min) + ", " +
                                    std::to_string(dec.max) + "]kHz · " + dec.reason);
          }
          continue;
        }

        // AUX 动态下限：min 与 max 联动，且 min 不得高于本轮最终上限。
        // 关键修复：min 可以降回“自己写过的值”（不是只能升），否则负载回落后
        // min 会把 max 顶住，write_max_freq 直接跳过，频率永久卡在高位。
        if (!game_active && !dry_run && !takeover_active) {
          const auto mi = aux_min_map.find(pl.policy);
          long want_min = (mi == aux_min_map.end()) ? 0 : mi->second;
          const auto fi = floor_map.find(pl.policy);
          if (fi != floor_map.end() && fi->second > want_min) want_min = fi->second;
          if (want_min > pl.final_max) want_min = pl.final_max;
          const bool gov_unsafe = policy_gov_unsafe(pl.policy);
          if (gov_unsafe) {
            if (aux_min_policies.count(pl.policy) != 0) {
              aux_min_policies.erase(pl.policy);
              aux_min_orig.erase(pl.policy);
              save_aux_min();
            }
          } else {
            const long cur_min =
                read_long_file(scaling_min_freq_path(pl.policy, cpufreq_root), 0);
            const auto own_it = aux_min_policies.find(pl.policy);
            const long own = own_it == aux_min_policies.end() ? 0 : own_it->second;
            const bool have_orig = aux_min_orig.count(pl.policy) != 0;
            if (want_min > 0) {
              long target = want_min;
              // 先不超过当前 max；下一轮再抬到最终值，避免 min>max 让内核拒绝
              const long cur_max =
                  read_long_file(scaling_max_freq_path(pl.policy, cpufreq_root), 0);
              if (cur_max > 0 && target > cur_max) target = cur_max;
              const bool lowering = cur_min > 0 && target < cur_min;
              const bool own_value = own > 0 && cur_min == own;
              // 只压自己写过的 min；厂商 boost 的 min 不动（除非用户关了 floor-only）
              const bool can_write = !lowering || own_value || !ap.min_floor_only;
              if (can_write && target != cur_min &&
                  exec_.write_min_freq(pl.policy, target, cur_min)) {
                // 按回读值记账：内核会把非频点值 clamp 到最近档，记成 target 会导致
                // 退出时「当前值 != 自己写的值」而跳过还原。
                const long applied =
                    read_long_file(scaling_min_freq_path(pl.policy, cpufreq_root), 0);
                const long stored = applied > 0 ? applied : target;
                if (!have_orig) aux_min_orig[pl.policy] = cur_min > 0 ? cur_min : 0;
                aux_min_policies[pl.policy] = stored;
                save_aux_min();
                if (own != stored) {
                  Logger::instance().info("AUX 动态下限 " + pl.policy + " = " +
                                          std::to_string(stored) + "kHz（min/max 联动，上限 " +
                                          std::to_string(pl.final_max) + "kHz）");
                }
              }
            } else if (own > 0) {
              long orig = 0;
              const auto oi = aux_min_orig.find(pl.policy);
              if (oi != aux_min_orig.end()) orig = oi->second;
              if (orig > 0 && cur_min > 0 && cur_min == own) {
                exec_.restore_min_freq(pl.policy, orig);
              }
              aux_min_policies.erase(pl.policy);
              aux_min_orig.erase(pl.policy);
              save_aux_min();
              Logger::instance().info("AUX 动态下限已释放 " + pl.policy);
            }
          }
        }
        // 先写下限再写上限：上一轮抬起来的 min 会让本轮的 max 写入被内核拒绝
        // （min > max），顺序反了会多丢一轮。

        if (is_crit) {
          // 关键簇：min=max=目标（Scene/FAS 的做法，锁住主线程所在簇的频率）。
          // 记录锁定前的 min，释放时还原它，而不是硬件最低。
          const long cur_min_live =
              read_long_file(scaling_min_freq_path(pl.policy, cpufreq_root), 0);
          if (exec_.lock_min_max(pl.policy, pl.final_max, cur_min_live, cur)) {
            if (min_locked_policy != pl.policy) {
              Logger::instance().info("FAS 关键簇 min=max 锁定 " + pl.policy + " = " +
                                      std::to_string(pl.final_max));
            }
            min_locked_policy = pl.policy;
            for (auto& p : policies) if (p.name == pl.policy) p.current_max = pl.final_max;
            long restore = 0;
            const auto oi = fas_min_orig.find(pl.policy);
            if (oi != fas_min_orig.end()) restore = oi->second;
            if (restore <= 0) {
              restore = cur_min_live;
              if (restore <= 0) {
                for (const auto& p : policies) {
                  if (p.name != pl.policy) continue;
                  restore = p.hardware_min;
                  if (restore <= 0 && !p.freqs.empty()) restore = p.freqs.back();
                  break;
                }
              }
              if (restore > 0) fas_min_orig[pl.policy] = restore;
            }
            if (!dry_run && restore > 0) {
              std::ofstream jf(fas_min_journal, std::ios::trunc);
              // 记 "policy 锁定的值 还原值"：崩溃后只有当前值仍等于锁定值才还原
              if (jf) jf << pl.policy << " " << pl.final_max << " " << restore << "\n";
            }
          }
        } else if (exec_.write_max_freq(pl.policy, pl.final_max, cur)) {
          for (auto& p : policies) if (p.name == pl.policy) p.current_max = pl.final_max;
        }
      }
    }

    // ── 内核参数漂移巡检 ──
    // 厂商 perfd 会周期性把 walt 的 hispeed_freq 之类改回自己的值（实测写 1267200 后
    // 几秒就变回 0），不巡检的话「98% 才升频」只在启动那几秒成立。
    if (!dry_run && (!gov_desired.empty() || !gov_tune_desired.empty())) {
      static long gov_check_ms = 0;
      if (t0 - gov_check_ms >= 30000) {
        gov_check_ms = t0;
        int fixed = 0;
        auto patrol = [&](const std::vector<std::pair<std::string, std::string>>& desired) {
          for (const auto& kv : desired) {
            const std::string cur = read_text_file(kv.first, "");
            if (cur.empty() || cur == kv.second) continue;
            int werr = 0;
            if (write_sysfs_node(kv.first, kv.second, &werr)) ++fixed;
          }
        };
        patrol(gov_desired);
        if (gov_tune) patrol(gov_tune_desired);
        if (fixed > 0) {
          Logger::instance().debug("内核参数漂移已纠正 " + std::to_string(fixed) + " 项");
        }
      }
    }

    // 状态发布放在每轮末尾：温度 / util / fps / 前台包都是本轮刚算出来的值，
    // 放在轮首会永远滞后一轮（WebUI 看到的监控数据对不上当前负载）。
    publish_state(state, gsm.package(), t0);
    if (once) break;

    // 睡眠到下一采样点（可被信号打断）
    // FAS 闭环是帧时间 P 控制，2 s 一轮会明显滞后；游戏态按控制器建议周期跑。
    long period_ms = ap.sample_ms;
    if (fas_active && fas_ctrl.params().enabled) {
      const long fas_period = fas_ctrl.sample_ms();
      if (fas_period > 0 && fas_period < period_ms) period_ms = fas_period;
    }
    // 熄屏且不在游戏：采样放慢到 IDLE_SAMPLE_MS（AZenith 空闲 poll 上限 5 s 的等价物）。
    // 熄屏时 AUX/场景本来就按息屏上限跑，2 s 一轮只是在白耗电。
    if (g_screen_off && !game_active) {
      const long idle_ms = cfg.get_long("IDLE_SAMPLE_MS", 5000);
      if (idle_ms > period_ms) period_ms = idle_ms;
    }
    const long round_cost = now_ms() - t0;
    if (round_cost > std::max(1500L, period_ms)) {
      Logger::instance().log_throttled(
          LogLevel::kWarn, "slow_round", 30000,
          "单轮耗时 " + std::to_string(round_cost) + "ms，超过采样周期 " +
              std::to_string(period_ms) + "ms（dumpsys/采样被阻塞？）");
    }
    long sleep_ms = period_ms - (now_ms() - t0);
    // 本轮探测超时（dumpsys 卡住）时不能变成 0 延迟忙循环：留一个最小让出点
    if (sleep_ms < 20) sleep_ms = 20;
    // 一次 poll 等到下一采样点，或被「配置 / 游戏名单 / App 上报 / 命令文件」唤醒。
    // 旧实现是 50ms 一片的 sleep_for 循环：2 秒周期要醒 40 次，纯白耗电，
    // 而且配置改了最多要等一个周期才生效。
    {
      const int wev = wakeup.wait(static_cast<int>(sleep_ms));
      if (wev != powerd::Wakeup::kNone) {
        Logger::instance().debug("事件唤醒 bits=" + std::to_string(wev));
        if (wev & powerd::Wakeup::kConfig) g_reload.store(true);
        if (wev & powerd::Wakeup::kGames) g_games_reload.store(true);
        if (wev & powerd::Wakeup::kAppFg) g_probe_now.store(true);
        if (wev & powerd::Wakeup::kCmd) handle_cmd_file(mod_dir);
      }
    }
  }

  if (!game_perms.empty()) {
    restore_perm_journal(perm_journal);
    game_perms.clear();
  }

  // ---- 退出清理：恢复原始 scaling_max_freq ----
  // 基线内核参数按写前的值还原（BASELINE_INIT_RESTORE=1 时）
  if (baseline_enabled && baseline_restore_on_exit && baseline_written.applied > 0) {
    BaselineOptions ropt = baseline_opt;
    ropt.dry_run = dry_run;
    restore_baseline(baseline_written, ropt);
  }
  Logger::instance().info("收到退出信号，正在恢复原始 scaling_max_freq");
  if (!dry_run) {
    for (const auto& o : originals) {
      if (o.aux_cap > 0) exec_.restore_max_freq(o.policy, o.aux_cap);
    }
    // max 先回到硬件最高，再还原 min：否则 orig min > 当前 max 会被内核拒绝。
    unlock_min_lock();
    restore_aux_min();
    restore_takeover_min();   // 频率接管：min 窗口还原成进入前的值
    // 账本保留：它是进入模块前的原始上限，卸载/下次启动还要用它，
    // 删掉就得靠"当前值"重新猜，等于把 ratchet 装回去。
    bool gpu_restore_ok = true;
    if (gpu.valid && gpu_original > 0) {
      gpu_restore_ok = gpu_exec.restore(gpu_original) && gpu_restore_ok;
      Logger::instance().info("GPU 上限已恢复 " + std::to_string(gpu_original));
    }
    // 下限也恢复成启动时读到的原值：热更新/停止后不要留下被压过的下限，
    // 否则下次启动读到的"原值"就是错的，越用越低。
    if (gpu.valid && !gpu.min_path.empty() && gpu_original_min > 0) {
      const long raw_min = gpu.min_is_mhz
                               ? std::max<long>(1, gpu_original_min / 1000000)
                               : gpu_original_min;
      std::ofstream mo(gpu.min_path);
      if (mo) {
        mo << raw_min << '\n';
        if (mo) {
          Logger::instance().info("GPU 下限已恢复 " + std::to_string(gpu_original_min));
        } else {
          gpu_restore_ok = false;
        }
      } else {
        gpu_restore_ok = false;
      }
    }
    // 只有全部写回成功才删账本；失败时保留，下次启动/卸载继续重试
    if (gpu_restore_ok) {
      ::unlink((mod_dir + "/run/gpu.saved").c_str());
    } else {
      Logger::instance().log_throttled(LogLevel::kWarn, "gpu_restore_keep", 300000,
          "GPU 恢复失败，保留 run/gpu.saved 待下次重试");
    }
    int gov_fail = 0;
    for (const auto& kvp : gov_param_backup) {
      std::ofstream rf(kvp.first);
      if (rf) { rf << kvp.second << '\n'; if (!rf) ++gov_fail; }
      else ++gov_fail;
    }
    for (const auto& kvp : gov_tune_backup) {
      std::ofstream rf(kvp.first);
      if (rf) { rf << kvp.second << '\n'; if (!rf) ++gov_fail; }
      else ++gov_fail;
    }
    const size_t gov_restored = gov_param_backup.size() + gov_tune_backup.size();
    if (gov_restored > 0) {
      Logger::instance().info("内核参数已恢复 " + std::to_string(gov_restored) + " 项");
    }
    if (gov_fail == 0) {
      ::unlink((mod_dir + "/run/gov_param.saved").c_str());
      ::unlink((mod_dir + "/run/gov_tune.saved").c_str());
    } else {
      Logger::instance().log_throttled(LogLevel::kWarn, "gov_restore_keep", 300000,
          "调速器参数恢复失败 " + std::to_string(gov_fail) + " 项，保留账本待下次重试");
    }
    for (const auto& g : gov_original) {
      const std::string node = cpufreq_root + "/" + g.first + "/scaling_governor";
      if (write_sysfs_node(node, g.second, nullptr)) {
        Logger::instance().info("调速器已恢复 " + g.first + " -> " + g.second);
      } else {
        Logger::instance().log_throttled(LogLevel::kWarn, "gov_restore:" + node, 60000,
                                         "调速器恢复失败 " + node);
      }
    }
  } else {
    Logger::instance().info("dry-run 模式，跳过恢复");
  }
  Logger::instance().info("powerd 退出，写入 " + std::to_string(exec_.write_count()) +
                          " 次，跳过 " + std::to_string(exec_.skip_count()) +
                          " 次，错误 " + std::to_string(exec_.error_count()) + " 次");
  if (daemon_mode) {
    DaemonState stopped;
    stopped.state = "normal";
    stopped.game_proc = "none";
    stopped.last_seen = std::to_string(now_ms());
    daemon.publish(stopped);
    daemon.release_lock();
  }
  return 0;
}
