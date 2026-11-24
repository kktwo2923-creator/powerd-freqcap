// 阶段三：FAS 后端（DryRun + FasProcessBackend）测试
// 约束：测试中绝不启动真实 fas-rs 进程，只验证 dry-run 路径与参数传递。
#include <cstdio>
#include <string>
#include <vector>

#include "game_state.hpp"

namespace {
int g_fail = 0;
void check(bool cond, const std::string& what) {
  if (!cond) { std::printf("FAIL: %s\n", what.c_str()); ++g_fail; }
}
}  // namespace

int main() {
  using namespace powerd;

  // ---- DryRunFasBackend 生命周期 ----
  {
    DryRunFasBackend b(true);
    check(!b.running(), "初始未运行");
    check(!b.has_recent_frame(1000, 100), "无帧时不应有 recent frame");
    check(b.start("com.example.game"), "dry-run start 应成功");
    check(b.running(), "启动后 running");
    b.note_frame(1000);
    check(b.has_recent_frame(1050, 100), "1000ms 内的帧应被识别");
    check(!b.has_recent_frame(2000, 100), "超时后的帧不应被识别");
    b.stop();
    check(!b.running(), "停止后不再 running");
  }

  // ---- FasProcessBackend dry-run：参数传递，不 fork ----
  {
    FasProcessBackend b("/opt/fas/bin/fas-rs", "/tmp/powerd-fas-test", true);
    check(b.dry_run(), "默认应为 dry-run");
    check(b.bin_path() == "/opt/fas/bin/fas-rs", "fas 路径可配置");
    check(b.run_dir() == "/tmp/powerd-fas-test", "run-dir 可配置");
    check(!b.running(), "dry-run 未启动真实进程时不算 running");
    check(b.start("com.example.game"), "dry-run start 返回成功");
    check(!b.has_recent_frame(1000, 100), "dry-run 无帧文件");
    b.stop();
    check(!b.running(), "dry-run stop 后仍不 running");
  }

  // ---- FasProcessBackend 非 dry-run 但二进制不存在：应安全失败，不崩溃 ----
  {
    FasProcessBackend b("/definitely/not/exists/fas-rs", "/tmp/powerd-fas-test2", false);
    bool ok = b.start("com.example.game");
    (void)ok;
    bool running = b.running();
    check(!running, "二进制不存在时不应报告存活");
    b.stop();
    check(!b.running(), "stop 后不应存活");
  }

  // ---- 状态机 + dry-run FAS 后端端到端 ----
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kAuto, 3000, 10000, &backend);
    gsm.set_games({"com.example.game"});
    check(gsm.is_game_package("com.example.game"), "游戏包识别");
    check(!gsm.is_game_package("com.other.app"), "非游戏包");

    long now = 1000;
    gsm.update("com.example.game", false, now);
    check(gsm.state() == GameState::kGameEnter, "进入游戏 -> game_enter");
    gsm.update("com.example.game", false, now);
    check(gsm.state() == GameState::kGameFas, "auto 且无风驰 -> game_fas");
    check(backend.running(), "game_fas 时 FAS 后端运行");

    // 无帧 -> 超时回落到 game_system
    gsm.update("com.example.game", false, now + 11000);
    check(gsm.state() == GameState::kGameSystem, "无帧超时 -> game_system");
    check(!backend.running(), "回落后 FAS 停止");

    // 退出 -> grace -> normal
    gsm.update("com.launcher", false, now + 12000);
    check(gsm.state() == GameState::kGameExitGrace, "离开游戏 -> grace");
    gsm.update("com.launcher", false, now + 16000);
    check(gsm.state() == GameState::kNormal, "grace 到期 -> normal");
  }

  if (g_fail == 0) std::printf("fas_backend_tests: OK\n");
  return g_fail == 0 ? 0 : 1;
}
