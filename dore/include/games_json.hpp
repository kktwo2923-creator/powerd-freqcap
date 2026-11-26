// games.json：逐游戏覆盖（可选，参考 AZenith 的 gamelist JSON）
//
// 格式（两级对象，值可以是字符串、数字或 true/false）：
// {
//   "com.miHoYo.Yuanshen": { "exit_grace_sec": 8, "keep_bg": "1", "takeover": "system" },
//   "com.tencent.tmgp.sgame": { "takeover": "fas" }
// }
//
// 目前只支持三个真正跨模块有意义的键：
//   exit_grace_sec : 这个游戏的退出宽限（秒）
//   keep_bg        : 焦点离开后是否允许靠后台进程续命（1/0）
//   takeover       : auto | fas | system（覆盖 GAME_TAKEOVER）
// 解析器刻意做成"宽松"：未知键忽略、单条坏了跳过、整体不抛异常。
#pragma once

#include <map>
#include <string>

namespace powerd {

struct GameOverride {
  long exit_grace_sec = -1;   // -1 = 未设置
  int keep_bg = -1;           // -1 = 未设置；0/1 覆盖
  std::string takeover;       // "" = 未设置；auto | fas | system

  bool empty() const {
    return exit_grace_sec < 0 && keep_bg < 0 && takeover.empty();
  }
};

// 解析 games.json 文本。返回能解析出来的条目；err 非空表示有语法问题（已跳过）。
std::map<std::string, GameOverride> parse_games_json(const std::string& text,
                                                     std::string* err);

}  // namespace powerd
