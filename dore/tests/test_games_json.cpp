// games.json 解析单测：正常 / 未知键 / 非对象值 / 坏语法 / 大小写 / 越界
#include "games_json.hpp"

#include <cstdio>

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
  // 1) 正常：两个包，三个键都覆盖
  {
    const char* js = R"({
      "com.miHoYo.Yuanshen": { "exit_grace_sec": 8, "keep_bg": "1", "takeover": "system" },
      "com.tencent.tmgp.sgame": { "takeover": "FAS" }
    })";
    std::string err;
    auto m = powerd::parse_games_json(js, &err);
    CHECK(err.empty());
    CHECK(m.size() == 2);
    CHECK(m["com.miHoYo.Yuanshen"].exit_grace_sec == 8);
    CHECK(m["com.miHoYo.Yuanshen"].keep_bg == 1);
    CHECK(m["com.miHoYo.Yuanshen"].takeover == "system");
    CHECK(m["com.tencent.tmgp.sgame"].takeover == "fas");   // 大小写归一
    CHECK(m["com.tencent.tmgp.sgame"].exit_grace_sec == -1); // 未设置
  }

  // 2) 未知键忽略、非对象值跳过、未知包不产生空条目
  {
    const char* js = R"({
      "a.b": { "fps": 120, "exit_grace": 5 },
      "c.d": 42,
      "e.f": { "keep_bg": true, "junk": { "x": [1,2] } }
    })";
    std::string err;
    auto m = powerd::parse_games_json(js, &err);
    CHECK(err.empty());
    CHECK(m.size() == 2);                 // c.d 不是对象 -> 不产生条目
    CHECK(m["a.b"].exit_grace_sec == 5);  // 别名 exit_grace
    CHECK(m["e.f"].keep_bg == 1);         // true
  }

  // 3) 坏语法：能解析的先保留，err 非空
  {
    const char* js = R"({ "a.b": { "keep_bg": 0 }, "c.d": { "keep_bg": )";
    std::string err;
    auto m = powerd::parse_games_json(js, &err);
    CHECK(!err.empty());
    CHECK(m.count("a.b") == 1);
    CHECK(m["a.b"].keep_bg == 0);
  }

  // 4) 空对象
  {
    std::string err;
    auto m = powerd::parse_games_json("{}", &err);
    CHECK(err.empty());
    CHECK(m.empty());
  }

  // 5) 非法值：负数/超范围宽限、非法 takeover、非法 bool -> 忽略
  {
    const char* js = R"({ "a.b": { "exit_grace_sec": -3, "keep_bg": "maybe", "takeover": "kernel" } })";
    std::string err;
    auto m = powerd::parse_games_json(js, &err);
    CHECK(err.empty());
    CHECK(m.empty());                    // 三个值都非法 -> 空条目被丢弃
  }

  // 6) 根节点不是对象
  {
    std::string err;
    auto m = powerd::parse_games_json("[]", &err);
    CHECK(!err.empty());
    CHECK(m.empty());
  }

  std::printf("games json tests passed\n");
  return 0;
}
