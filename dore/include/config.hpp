// powerd-core: 自适配动态限频 v1.2.5 AUX 控制核心
// 配置解析（KEY=VALUE 白名单）
#pragma once

#include <map>
#include <string>
#include <vector>

namespace powerd {

// 配置来源：命令行 > 配置文件 > 内置默认值
class ConfigLoader {
 public:
  // 从配置文件加载（KEY=VALUE 白名单，不执行任何内容）
  bool load_file(const std::string& path, std::string* err = nullptr);
  // 命令行覆盖项，形如 KEY=VALUE
  bool apply_override(const std::string& kv, std::string* err = nullptr);
  // 内置默认值（与 v1.2.5 一致）
  void load_defaults();

  bool has(const std::string& key) const;
  std::string get_str(const std::string& key, const std::string& def = "") const;
  long get_long(const std::string& key, long def = 0) const;
  double get_double(const std::string& key, double def = 0.0) const;
  // 布尔：1/true/yes/on/enable 均视为真
  bool get_bool(const std::string& key, bool def = false) const;

  const std::map<std::string, std::string>& all() const { return kv_; }
  // 已解析的键白名单（用于日志与校验）
  const std::vector<std::string>& known_keys() const { return known_keys_; }
  void register_key(const std::string& key) { known_keys_.push_back(key); }

 private:
  bool key_allowed(const std::string& key) const;
  std::map<std::string, std::string> kv_;
  std::vector<std::string> known_keys_;
};

// 解析单行配置内容为键值对；返回 false 表示行被忽略（注释/空行/非法）
bool parse_config_line(const std::string& line, std::string* key, std::string* value);

}  // namespace powerd
