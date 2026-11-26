#pragma once
#include <string>
#include <vector>
#include <set>
#include <sys/types.h>
namespace powerd {
enum class GameState { kNormal, kGameEnter, kGameFas, kGameSystem, kGameExitGrace };
const char* game_state_name(GameState state);
enum class GameTakeover { kAuto, kSystem, kFas };
GameTakeover parse_game_takeover(const std::string& value);
// FAS 抽象接口（阶段三：接入真实 fas-rs 进程）
class FasBackend {
 public:
  virtual ~FasBackend() = default;
  virtual bool start(const std::string& package) = 0;
  virtual void stop() = 0;
  virtual bool running() const = 0;
  virtual bool has_recent_frame(long now_ms, long timeout_ms) const = 0;
};
// Phase-2 lifecycle adapter. It deliberately does not implement fas-rs.
class DryRunFasBackend final : public FasBackend {
 public:
  explicit DryRunFasBackend(bool dry_run = true) : dry_run_(dry_run) {}
  bool start(const std::string& package) override;
  void stop() override;
  bool running() const override { return running_; }
  bool has_recent_frame(long now_ms, long timeout_ms) const override;
  void note_frame(long now_ms) { last_frame_ms_ = now_ms; }
 private:
  bool dry_run_ = true;
  bool running_ = false;
  long last_frame_ms_ = -1;
  std::string package_;
};
// 阶段三：真实 fas-rs 进程后端
//  - bin_path : fas-rs 可执行文件路径
//  - run_dir : 运行期目录（写 fas.pid / fas.cmd / last_frame_ms）
//  - dry_run : 默认 true，只记录日志不真正 fork 进程
class FasProcessBackend final : public FasBackend {
 public:
  FasProcessBackend(std::string bin_path = "fas-rs",
                    std::string run_dir = "/run/powerd-fas",
                    bool dry_run = true);
  ~FasProcessBackend() override;
  bool start(const std::string& package) override;
  void stop() override;
  bool running() const override;
  bool has_recent_frame(long now_ms, long timeout_ms) const override;
  const std::string& bin_path() const { return bin_path_; }
  const std::string& run_dir() const { return run_dir_; }
  bool dry_run() const { return dry_run_; }
  long pid() const { return pid_; }
  // SIGHUP 热更新：停止旧进程并替换 bin/run_dir/dry_run。
  void reconfigure(const std::string& bin_path, const std::string& run_dir, bool dry_run);
 private:
  std::string bin_path_;
  std::string run_dir_;
  std::string package_;
  bool dry_run_ = true;
  mutable pid_t pid_ = -1;
  mutable bool running_ = false;
  // 帧新鲜度：不要求 fas-rs 的时间戳与我们的 steady_clock 同源（fas-rs 写
  // CLOCK_MONOTONIC、容器/PRoot 里 /proc/uptime 是 CLOCK_BOOTTIME，两者能差出
  // suspend 时间）。判据改成「时间戳值有变化」+ 本地记录变化时刻。
  mutable bool stamp_valid_ = false;
  mutable long last_stamp_ = -1;
  mutable long stamp_ms_ = 0;
};
std::vector<std::string> read_games_file(const std::string& path);
std::vector<std::string> parse_games_csv(const std::string& value);
class GameStateMachine {
 public:
  GameStateMachine(GameTakeover takeover = GameTakeover::kAuto,
                   long exit_grace_ms = 3000, long no_frame_timeout_ms = 10000,
                   FasBackend* backend = nullptr);
  void set_backend(FasBackend* backend) { backend_ = backend; }
  void set_takeover(GameTakeover takeover) { takeover_ = takeover; }
  // SIGHUP 热更新：宽限期/无帧超时在构造后仍可改，否则保存设置要重启守护。
  void set_exit_grace_ms(long v) { exit_grace_ms_ = v > 0 ? v : 0; }
  void set_no_frame_timeout_ms(long v) { no_frame_timeout_ms_ = v > 0 ? v : 0; }
  void set_games(const std::vector<std::string>& games);
  bool is_game_package(const std::string& package) const;
  // 供外部做「可见窗口 / 后台进程」兜底判定时取当前名单
  const std::set<std::string>& games() const { return games_; }
  void update(const std::string& foreground_package, bool fengchi_available, long now_ms);
  GameState state() const { return state_; }
  const std::string& package() const { return package_; }
  long grace_deadline_ms() const { return grace_deadline_ms_; }
 private:
  GameState state_ = GameState::kNormal;
  GameTakeover takeover_;
  long exit_grace_ms_, no_frame_timeout_ms_;
  long grace_deadline_ms_ = -1;
  std::string package_;
  std::set<std::string> games_;
  FasBackend* backend_ = nullptr;
};
}  // namespace powerd
