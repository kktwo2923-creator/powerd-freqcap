// games.txt 名单与 games.json 键的并集（与 main.cpp apply_games_union 语义一致）
#pragma once

#include "games_json.hpp"
#include "mod_path.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace powerd {

// 以 games.txt 名单为底，把 games.json 中尚未出现的键（去掉 :process 后缀）追加进去。
inline std::vector<std::string> union_games_with_overrides(
    const std::vector<std::string>& games,
    const std::map<std::string, GameOverride>& game_overrides) {
  std::vector<std::string> list = games;
  std::set<std::string> seen;
  for (const auto& x : list) {
    const auto n = strip_pkg_process_suffix(x);
    if (!n.empty()) seen.insert(n);
  }
  for (const auto& kv : game_overrides) {
    const auto k = strip_pkg_process_suffix(kv.first);
    if (!k.empty() && seen.insert(k).second) list.push_back(k);
  }
  return list;
}

}  // namespace powerd
