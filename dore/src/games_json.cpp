#include "games_json.hpp"

#include <cctype>
#include <cstdlib>

namespace powerd {
namespace {

bool ieq(const std::string& a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i]; ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  }
  return i == a.size() && b[i] == '\0';
}

bool to_bool(const std::string& v, int* out) {
  if (v == "1" || ieq(v, "true") || ieq(v, "yes")) { *out = 1; return true; }
  if (v == "0" || ieq(v, "false") || ieq(v, "no")) { *out = 0; return true; }
  return false;
}

struct Parser {
  explicit Parser(const std::string& text) : s(text) {}
  const std::string& s;
  size_t i = 0;
  std::string err;

  void ws() {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
  }
  bool peek(char c) {
    ws();
    return i < s.size() && s[i] == c;
  }
  bool eat(char c) {
    ws();
    if (i < s.size() && s[i] == c) { ++i; return true; }
    return false;
  }
  bool str(std::string* out) {
    ws();
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out->clear();
    while (i < s.size()) {
      const char c = s[i++];
      if (c == '\\') {
        if (i < s.size()) out->push_back(s[i++]);
        continue;
      }
      if (c == '"') return true;
      out->push_back(c);
    }
    return false;
  }
  // 读一个标量（数字/true/false/裸词）；字符串走 str()。
  // 遇到对象/数组返回 false，由调用方 skip_value() 整段跳过。
  bool scalar(std::string* out) {
    ws();
    if (i >= s.size()) return false;
    if (s[i] == '"') return str(out);
    if (s[i] == '{' || s[i] == '[') return false;
    const size_t b = i;
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' &&
           !std::isspace(static_cast<unsigned char>(s[i])))
      ++i;
    if (i == b) return false;
    *out = s.substr(b, i - b);
    return true;
  }
  // 跳过任意值（对象/数组/标量），用于未知字段
  void skip_value() {
    ws();
    if (i >= s.size()) return;
    if (s[i] == '"') { std::string t; str(&t); return; }
    if (s[i] == '{' || s[i] == '[') {
      char open = s[i], close = (open == '{') ? '}' : ']';
      int depth = 0;
      while (i < s.size()) {
        if (s[i] == open) ++depth;
        else if (s[i] == close) { --depth; if (depth == 0) { ++i; return; } }
        else if (s[i] == '"') { std::string t; str(&t); continue; }
        ++i;
      }
      return;
    }
    while (i < s.size() && s[i] != ',' && s[i] != '}') ++i;
  }
};

void apply_field(const std::string& key, const std::string& val, GameOverride* ov) {
  if (key == "exit_grace_sec" || key == "exit_grace") {
    char* end = nullptr;
    const long v = std::strtol(val.c_str(), &end, 10);
    if (end != val.c_str() && v >= 0 && v <= 120) ov->exit_grace_sec = v;
  } else if (key == "keep_bg") {
    int b = 0;
    if (to_bool(val, &b)) ov->keep_bg = b;
  } else if (key == "takeover") {
    std::string v;
    for (char c : val) v.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    if (v == "auto" || v == "fas" || v == "system") ov->takeover = v;
  }
}

}  // namespace

std::map<std::string, GameOverride> parse_games_json(const std::string& text,
                                                     std::string* err) {
  std::map<std::string, GameOverride> out;
  Parser p(text);
  p.ws();
  if (!p.eat('{')) {
    if (err) *err = "根节点不是对象";
    return out;
  }
  while (true) {
    p.ws();
    if (p.i >= p.s.size()) break;
    if (p.peek('}')) { p.eat('}'); break; }
    std::string pkg;
    if (!p.str(&pkg)) {
      if (err) *err = "包名（对象键）解析失败";
      break;
    }
    if (!p.eat(':')) {
      if (err) *err = "缺少冒号";
      break;
    }
    if (!p.eat('{')) {
      // 值不是对象：整个跳过（宽松）
      p.skip_value();
      p.eat(',');
      continue;
    }
    GameOverride ov;
    while (true) {
      p.ws();
      if (p.i >= p.s.size()) { if (err) *err = "对象未闭合"; break; }
      if (p.peek('}')) { p.eat('}'); break; }
      std::string key, val;
      if (!p.str(&key)) {
        if (err) *err = "字段名解析失败";
        p.skip_value();
        p.eat(',');
        continue;
      }
      if (!p.eat(':')) {
        if (err) *err = "字段缺少冒号";
        break;
      }
      if (p.scalar(&val)) apply_field(key, val, &ov);
      else p.skip_value();
      p.eat(',');
    }
    if (!pkg.empty() && !ov.empty()) out[pkg] = ov;
    p.eat(',');
  }
  return out;
}

}  // namespace powerd
