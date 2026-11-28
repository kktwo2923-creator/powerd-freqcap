// AC-3：复现 apply_games_union 语义（games.txt ∪ games.json 键），断言 json 独有键 is_game_package 为真
#include "game_state.hpp"
#include "games_json.hpp"
#include "games_union.hpp"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

using powerd::GameOverride;
using powerd::GameStateMachine;
using powerd::GameTakeover;
using powerd::DryRunFasBackend;
using powerd::parse_games_json;
using powerd::union_games_with_overrides;

namespace {
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
      return 1;                                                              \
    }                                                                        \
  } while (0)
}  // namespace

int main() {
  // 1) games.txt 名单 + 仅出现在 games.json 的键 → json 独有键视为游戏
  {
    const std::vector<std::string> games = {"com.txt.only", "com.shared.game:ui"};
    std::string err;
    auto overrides = parse_games_json(
        R"({
          "com.json.only": { "keep_bg": "1" },
          "com.shared.game:push": { "takeover": "system" },
          "com.json.suffixed:ui": { "exit_grace_sec": 5 }
        })",
        &err);
    CHECK(err.empty());
    CHECK(overrides.count("com.json.only") == 1);
    CHECK(overrides.count("com.shared.game:push") == 1);
    CHECK(overrides.count("com.json.suffixed:ui") == 1);

    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kAuto, 3000, 10000, &backend);
    gsm.set_games(union_games_with_overrides(games, overrides));

    CHECK(gsm.is_game_package("com.txt.only"));
    CHECK(gsm.is_game_package("com.shared.game"));
    CHECK(gsm.is_game_package("com.shared.game:ui"));
    CHECK(gsm.is_game_package("com.json.only"));           // json 独有键
    CHECK(gsm.is_game_package("com.json.suffixed"));      // json 独有键（去后缀）
    CHECK(gsm.is_game_package("com.json.suffixed:ui"));
    CHECK(!gsm.is_game_package("com.not.listed"));
  }

  // 2) 热加载语义：先只有 txt，json 独有键为假；再次并入后为真（对应只改 json 后重跑 apply_games_union）
  {
    const std::vector<std::string> games = {"com.txt.only"};
    DryRunFasBackend backend(true);
    GameStateMachine gsm(GameTakeover::kAuto, 3000, 10000, &backend);
    std::map<std::string, GameOverride> empty;
    gsm.set_games(union_games_with_overrides(games, empty));
    CHECK(gsm.is_game_package("com.txt.only"));
    CHECK(!gsm.is_game_package("com.json.only"));

    std::string err;
    auto overrides = parse_games_json(R"({ "com.json.only": { "keep_bg": "1" } })", &err);
    CHECK(err.empty());
    gsm.set_games(union_games_with_overrides(games, overrides));
    CHECK(gsm.is_game_package("com.txt.only"));
    CHECK(gsm.is_game_package("com.json.only"));
  }

  std::fprintf(stdout, "all games union tests passed\n");
  return 0;
}
