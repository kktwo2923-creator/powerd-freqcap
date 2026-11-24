// SoC 基线档案（借鉴 CSet 的 profiles/<SoC>.toml 思路，只保留我们真正会写的那几个键）
//
// 文件位置：<模块目录>/profiles/<SoC>.toml
// 匹配：读 ro.board.platform / ro.soc.model / ro.hardware，与 [soc] aliases 比对
//
// 支持的最小语法（够用即可，不追求完整 TOML）：
//   [soc]
//   aliases = ["SM8850", "canoe"]
//
//   [policy.policy0]
//   soft_limit = 2899200            # 日常绝对上限（kHz），0 = 不限制
//   target_loads = "78 1400000:82 2200000:90"
//   hispeed_freq = 0                # kHz，0 = 抑制跃迁
//   up_rate_limit_us = 2000
//   down_rate_limit_us = 0
//
// 语义：soft_limit 是"红线"（绝对值优先于配置里的百分比），游戏态自动解除；
//       target_loads / hispeed_freq / *rate_limit_us 写入 policy*/<当前调速器>/ 下的同名节点，
//       节点不存在就跳过（不同 governor 参数名不一样，不报错）。
#pragma once

#include <map>
#include <string>
#include <vector>

namespace powerd {

struct PolicyProfile {
  std::string policy;              // policy0 / policy6 …
  long soft_limit = 0;             // kHz；0 = 不限制（上限，向下取整）
  long floor = 0;                  // kHz；0 = 不限制（下限，只抬不压、向上取整）
  std::string target_loads;        // 原样字符串，空 = 不写
  long hispeed_freq = -1;          // kHz；-1 = 不写，0 = 显式抑制跃迁
  long up_rate_limit_us = -1;      // <0 = 不写
  long down_rate_limit_us = -1;
  // ---- walt 专属参数（节点不存在时 apply 会跳过，换成 schedutil 也不报错）----
  long hispeed_load = -1;          // 升频阈值负载%（walt 的"up_threshold"）；<0 = 不写
  long hispeed_cond_freq = -1;     // 条件升频起点 kHz（已跑到这档以上时提前跃迁）；<0 = 不写
  long pl = -1;                    // 预测负载开关 0/1（walt: pl）；<0 = 不写
  long rtg_boost_freq = -1;        // RTG 任务保底频率 kHz；<0 = 不写
  std::string boost;               // 负载偏移量，可为负（-5/0）；空 = 不写
};

// 按"簇角色/排名"给的百分比档（换机型不用改绝对频率）：
//   排名 0 = 最小簇（little）… 最后一个 = prime；[cluster.mid] 覆盖中间所有簇
struct ClusterBand {
  int soft_limit_pct = 0;   // 上限 = 该簇 hw max × pct%（0 = 不设上限）
  int floor_pct = 0;        // 下限 = 该簇 hw max × pct%（0 = 不设下限）
  bool set() const { return soft_limit_pct > 0 || floor_pct > 0; }
};

struct SocProfile {
  std::string soc;                                   // [soc] soc / 文件名
  std::vector<std::string> aliases;                   // 匹配别名
  std::map<std::string, PolicyProfile> policies;      // policy 名 → 参数
  std::map<int, ClusterBand> bands;                   // 排名 → 档位
  ClusterBand band_little, band_mid, band_prime;      // 角色 → 档位（优先级高于排名）
  bool loaded = false;
  std::string source;                                 // 实际加载的文件路径

  const PolicyProfile* policy(const std::string& name) const {
    const auto it = policies.find(name);
    return it == policies.end() ? nullptr : &it->second;
  }
};

// 取第 idx 个簇（共 total 个，按频率升序）的档位：角色优先，其次排名，最后 mid 兜底
const ClusterBand* band_for(const SocProfile& prof, int idx, int total);

// 解析单个 profile 文件；失败返回 loaded=false 的对象（不抛异常）
SocProfile load_profile_file(const std::string& path);

// 按 SoC 名在 dir 下找 profile：先精确 <soc>.toml，再扫描所有 *.toml 用 aliases 匹配
SocProfile load_profile_for_soc(const std::string& dir, const std::string& soc_key);

// 读本机 SoC 标识（ro.board.platform + ro.soc.model + ro.hardware 拼起来）
std::string detect_soc_key();

}  // namespace powerd
