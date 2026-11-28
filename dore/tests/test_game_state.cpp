// 游戏状态机行为验证：normal/game_enter/game_fas/game_system/game_exit_grace
#include <cassert>
#include <fstream>
#include <iostream>
#include <vector>

#include "game_state.hpp"

using namespace powerd;

namespace {
const char* kGames = "/tmp/powerd-games-test.txt";

void write_games(const std::vector<std::string>& g) {
  std::ofstream f(kGames);
  for (const auto& x : g) f << x << "\n";
}
}  // namespace

int main() {
  // --- 游戏包列表读取 ---
  write_games({"com.example.game1", "# comment", "com.example.game2"});
  auto g = read_games_file(kGames);
  assert(g.size() == 2);
  assert(g[0] == "com.example.game1" && g[1] == "com.example.game2");
  auto csv = parse_games_csv("a.b, c.d ,");
  assert(csv.size() == 2 && csv[0] == "a.b" && csv[1] == "c.d");
  assert(parse_game_takeover("system") == GameTakeover::kSystem);
  assert(parse_game_takeover("fas") == GameTakeover::kFas);
  assert(parse_game_takeover("auto") == GameTakeover::kAuto);
  assert(parse_game_takeover("bogus") == GameTakeover::kAuto);

  // --- 场景 1：auto + 无风驰 → game_enter → game_fas ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kAuto, 3000, 10000, &backend);
    gsm.set_games(g);
    assert(gsm.state() == GameState::kNormal);
    gsm.update("com.example.game1", false, 1000);
    assert(gsm.state() == GameState::kGameEnter);
    gsm.update("com.example.game1", false, 2000);
    assert(gsm.state() == GameState::kGameFas);
    assert(backend.running());
    std::cout << "scenario1 state=" << game_state_name(gsm.state()) << "\n";
  }

  // --- 场景 2：auto + 风驰存在 → game_system ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kAuto, 3000, 10000, &backend);
    gsm.set_games(g);
    gsm.update("com.example.game1", true, 1000);
    assert(gsm.state() == GameState::kGameEnter);
    gsm.update("com.example.game1", true, 2000);
    assert(gsm.state() == GameState::kGameSystem);
    assert(!backend.running());
    std::cout << "scenario2 state=" << game_state_name(gsm.state()) << "\n";
  }

  // --- 场景 3：GAME_TAKEOVER=system 强制系统接管 ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kSystem, 3000, 10000, &backend);
    gsm.set_games(g);
    gsm.update("com.example.game1", false, 1000);
    gsm.update("com.example.game1", false, 2000);
    assert(gsm.state() == GameState::kGameSystem);
  }

  // --- 场景 4：GAME_TAKEOVER=fas 强制 FAS ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kFas, 3000, 10000, &backend);
    gsm.set_games(g);
    gsm.update("com.example.game1", true, 1000);
    gsm.update("com.example.game1", true, 2000);
    assert(gsm.state() == GameState::kGameFas);
    assert(backend.running());
  }

  // --- 场景 5：游戏退出 → grace → 超时回 normal ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kFas, 3000, 10000, &backend);
    gsm.set_games(g);
    gsm.update("com.example.game1", false, 1000);
    gsm.update("com.example.game1", false, 2000);
    assert(gsm.state() == GameState::kGameFas);
    gsm.update("com.android.launcher", false, 3000);
    assert(gsm.state() == GameState::kGameExitGrace);
    assert(!backend.running());
    gsm.update("com.android.launcher", false, 5000);  // 仍在宽限期内
    assert(gsm.state() == GameState::kGameExitGrace);
    gsm.update("com.android.launcher", false, 6000);  // 超过 3000ms 宽限
    assert(gsm.state() == GameState::kNormal);
    std::cout << "scenario5 state=" << game_state_name(gsm.state()) << "\n";
  }

  // --- 场景 6：宽限期内游戏重现 → 回到 game_enter ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kFas, 3000, 10000, &backend);
    gsm.set_games(g);
    gsm.update("com.example.game2", false, 1000);
    gsm.update("com.example.game2", false, 2000);
    assert(gsm.state() == GameState::kGameFas);
    gsm.update("com.android.launcher", false, 3000);
    assert(gsm.state() == GameState::kGameExitGrace);
    gsm.update("com.example.game2", false, 4000);
    assert(gsm.state() == GameState::kGameEnter);
    gsm.update("com.example.game2", false, 5000);
    assert(gsm.state() == GameState::kGameFas);
  }

  // --- 场景 7：FAS 无帧超时 → game_system ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kFas, 3000, 10000, &backend);
    gsm.set_games(g);
    gsm.update("com.example.game1", false, 1000);
    gsm.update("com.example.game1", false, 2000);
    assert(gsm.state() == GameState::kGameFas);
    // 注入一帧后等待超过 10s 无帧超时
    backend.note_frame(3000);
    gsm.update("com.example.game1", false, 5000);
    assert(gsm.state() == GameState::kGameFas);  // 仍有近期帧
    gsm.update("com.example.game1", false, 14000);
    assert(gsm.state() == GameState::kGameSystem);
    assert(!backend.running());
    std::cout << "scenario7 state=" << game_state_name(gsm.state()) << "\n";
  }

  // --- 场景 8：非游戏包保持 normal ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kAuto, 3000, 10000, &backend);
    gsm.set_games(g);
    gsm.update("com.android.launcher", false, 1000);
    gsm.update("com.android.launcher", false, 2000);
    assert(gsm.state() == GameState::kNormal);
  }

  // --- 场景 9：games.txt / 前台带 :process 后缀仍识别为游戏 ---
  {
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kAuto, 3000, 10000, &backend);
    gsm.set_games({"com.example.game1:ui", "com.example.game2"});
    assert(gsm.is_game_package("com.example.game1"));
    assert(gsm.is_game_package("com.example.game1:push"));
    gsm.update("com.example.game1:ui", false, 1000);
    assert(gsm.state() == GameState::kGameEnter);
    assert(gsm.package() == "com.example.game1");
  }

  std::cout << "all game state tests passed\n";
  return 0;
}
