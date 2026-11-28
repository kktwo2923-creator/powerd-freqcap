// 模块相对路径与包名归一化（可离线单测）
#pragma once

#include <string>

namespace powerd {

// 相对路径拼到模块目录；已是绝对路径（或以空路径）则原样返回。
inline std::string resolve_mod_path(const std::string& mod_dir, const std::string& p) {
  if (!p.empty() && p.front() != '/') return mod_dir + "/" + p;
  return p;
}

// 去掉 `pkg:process` 的进程后缀（截到第一个 ':'）。
inline std::string strip_pkg_process_suffix(const std::string& p) {
  const auto pos = p.find(':');
  return pos == std::string::npos ? p : p.substr(0, pos);
}

}  // namespace powerd
