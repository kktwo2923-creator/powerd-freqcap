#include "gpu_control.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

#include "logger.hpp"
#include "sampler.hpp"

namespace powerd {
namespace {

// 本地单调时钟：main.cpp 的 now_ms() 在匿名命名空间里，跨翻译单元不可见
long mono_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

const char* kKgslBase = "/sys/class/kgsl/kgsl-3d0";

std::string read_first_line(const std::string& path) {
  std::ifstream in(path);
  if (!in) return "";
  std::string s;
  std::getline(in, s);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  return s;
}

long read_num(const std::string& path, long def = 0) {
  const std::string s = read_first_line(path);
  if (s.empty()) return def;
  try {
    return std::stol(s);
  } catch (...) {
    return def;
  }
}

// is_mhz = true 时把 MHz 表换算成 Hz：/sys/kernel/gpu/gpu_freq_table 只有 16 个 MHz 值，
// 而 kgsl 的 gpu_available_frequencies 是 Hz。两者混用会让 38% 的封顶算成 456（Hz 语义）。
std::vector<long> parse_freq_list(const std::string& path, bool is_mhz = false) {
  std::vector<long> out;
  const std::string s = read_first_line(path);
  if (s.empty()) return out;
  std::istringstream is(s);
  long v = 0;
  while (is >> v) out.push_back(is_mhz ? v * 1000000L : v);
  std::sort(out.begin(), out.end(), std::greater<long>());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

bool file_exists(const std::string& path) {
  std::ifstream in(path);
  return in.good();
}

}  // namespace

GpuDevice discover_gpu_device() {
  GpuDevice g;
  g.base_path = kKgslBase;

  // 型号优先读 gpu_model；没有则退回 kgsl 的 gpu_model / 常见替代
  g.model = read_first_line(std::string(kKgslBase) + "/gpu_model");
  if (g.model.empty()) g.model = read_first_line(std::string(kKgslBase) + "/gpu_model_name");

  // ── 上限节点优先级 ──
  // 1) /sys/kernel/gpu/gpu_max_clock：8 Elite Gen5（SM8850）上**唯一可写的频率上限**，
  //    单位 MHz。kgsl 下的 max_gpuclk / max_pwrlevel 是 0444，chmod 之后才能写，
  //    而且它们管的是「档位天花板」，perfd 会按档位立刻把频率顶回去。
  //    实测：只写 kgsl 节点 → GPU 上限始终停在 1200MHz（配置形同虚设）。
  // 2) kgsl max_gpuclk（老平台可写）
  // 3) devfreq max_freq（MTK / 老高通）
  const std::string kern_gpu_max = "/sys/kernel/gpu/gpu_max_clock";
  const std::string kern_gpu_min = "/sys/kernel/gpu/gpu_min_clock";
  const std::string kern_gpu_cur = "/sys/kernel/gpu/gpu_clock";
  const std::string kern_freq_table = "/sys/kernel/gpu/gpu_freq_table";
  const std::string max_gpuclk = std::string(kKgslBase) + "/max_gpuclk";
  if (file_exists(kern_gpu_max)) {
    g.max_path = kern_gpu_max;
    g.max_is_mhz = true;
    if (file_exists(kern_gpu_min)) { g.min_path = kern_gpu_min; g.min_is_mhz = true; }
    if (file_exists(kern_gpu_cur)) g.cur_path = kern_gpu_cur;
    // 频率表：优先 /sys/kernel/gpu/gpu_freq_table（MHz），否则 kgsl 的 Hz 表
    g.freqs = parse_freq_list(kern_freq_table, true);
  }
  if (g.max_path.empty()) {
    if (file_exists(max_gpuclk)) {
      g.max_path = max_gpuclk;
    } else {
      const std::string dev = "/sys/class/devfreq/gpufreq/max_freq";
      if (file_exists(dev)) g.max_path = dev;
    }
  }

  if (g.cur_path.empty()) {
    const std::string gpuclk = std::string(kKgslBase) + "/gpuclk";
    if (file_exists(gpuclk)) g.cur_path = gpuclk;
  }

  // 档位上限节点：kgsl 的实际限制是 max_pwrlevel（0 = 最高档），必须一起写
  const std::string max_pwrlevel = std::string(kKgslBase) + "/max_pwrlevel";
  if (file_exists(max_pwrlevel)) g.max_pwrlevel_path = max_pwrlevel;

  // 频率表：kgsl 表优先（Hz，且与 max_pwrlevel 的档位索引一一对应）。
  // 注意不能无条件覆盖上面按 /sys/kernel/gpu/gpu_max_clock 探测时读到的表：
  // SM8850 这类平台的 kgsl 节点不可读，覆盖成空表后 hardware_max 也从 kgsl 读成 0，
  // 结果 valid=false —— 整个 GPU 限频静默失效（实测「配了 38% 但什么都不写」）。
  {
    std::vector<long> kgsl_freqs =
        parse_freq_list(std::string(kKgslBase) + "/gpu_available_frequencies");
    if (kgsl_freqs.empty()) {
      kgsl_freqs = parse_freq_list(std::string(kKgslBase) + "/freq_table_mhz", true);
    }
    if (!kgsl_freqs.empty()) g.freqs = std::move(kgsl_freqs);
  }
  if (!g.freqs.empty()) {
    g.hardware_max = g.freqs.front();
  } else if (!g.max_path.empty()) {
    // 没有频率表：上限节点自己就是最高档。MHz 节点（gpu_max_clock）统一换算成 Hz，
    // 否则 hardware_max=578 会让 38% 算成 219Hz，写回节点时再 /1e6 = 0。
    long hw = read_num(g.max_path, 0);
    if (hw > 0 && g.max_is_mhz && hw < 100000) hw *= 1000000L;
    g.hardware_max = hw;
    if (hw > 0) g.freqs.push_back(hw);
  }
  g.current_max = read_num(g.max_path, g.hardware_max);
  // MHz 节点（/sys/kernel/gpu/gpu_max_clock）读出来是 578 这种，内部统一用 Hz，
  // 否则退出还原时 578/1e6 会写成 0（实测把 GPU 上限写成了 160MHz 的最低频）
  if (g.max_is_mhz && g.current_max > 0 && g.current_max < 100000) g.current_max *= 1000000L;
  g.name = "kgsl-3d0";
  g.valid = !g.max_path.empty() && g.hardware_max > 0;

  // 下限节点：与上限节点同前缀（max_gpuclk -> min_gpuclk / max_freq -> min_freq），
  // 部分平台只给 gpu_min_clock（MHz 单位）。找不到就禁用下限维护。
  if (!g.max_path.empty()) {
    const size_t slash = g.max_path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "" : g.max_path.substr(0, slash + 1);
    const std::string leaf = slash == std::string::npos ? g.max_path : g.max_path.substr(slash + 1);
    struct { const char* leaf; const char* repl; bool mhz; } kMinCands[] = {
        {"max_gpuclk", "min_gpuclk", true},        // 大部分 kgsl
        {"max_clock_mhz", "min_clock_mhz", true},  // 部分高通/MTK（如 SM8850）
        {"max_clock_mhz", "gpu_min_clock", true},  // 同前缀无 min_clock_mhz 时的别名
        {"max_freq", "min_freq", false},           // devfreq
        {"max_clock", "min_clock", false},
        {"gpu_max_clock", "gpu_min_clock", true},
    };
    // 先按同前缀替换找；再退化为「同目录逐个试候选」
    for (const auto& c : kMinCands) {
      if (leaf != c.leaf) continue;
      const std::string cand = dir + c.repl;
      if (file_exists(cand)) {
        g.min_path = cand;
        g.min_is_mhz = c.mhz;
        break;
      }
    }
    if (g.min_path.empty()) {
      // SM8850 这类：max 节点是 max_gpuclk，但下限只给了 min_clock_mhz，前缀对不上
      for (const auto& c : kMinCands) {
        const std::string cand = dir + c.repl;
        if (file_exists(cand)) {
          g.min_path = cand;
          g.min_is_mhz = c.mhz;
          break;
        }
      }
    }
  }
  if (!g.freqs.empty()) g.hardware_min = g.freqs.back();
  return g;
}

long gpu_cap_for_pct(const GpuDevice& gpu, int pct) {
  if (!gpu.valid || gpu.hardware_max <= 0) return 0;
  if (pct <= 0) return 0;
  if (pct > 100) pct = 100;
  long target = gpu.hardware_max * pct / 100;
  if (target <= 0) return 0;
  if (gpu.freqs.size() < 2) return target;
  // 向下吸附到第一个不超过目标的频点
  for (long f : gpu.freqs) {
    if (f <= target) return f;
  }
  return gpu.freqs.back();
}

GpuCapExecutor::GpuCapExecutor(bool dry_run, const GpuDevice& gpu)
    : dry_run_(dry_run), gpu_(gpu) {}

namespace {
long gpu_pwrlevel_for(const GpuDevice& gpu, long value) {
  if (gpu.max_pwrlevel_path.empty() || gpu.freqs.empty() || value <= 0) return -1;
  for (size_t i = 0; i < gpu.freqs.size(); ++i) {
    if (gpu.freqs[i] <= value) return static_cast<long>(i);
  }
  return -1;
}

bool write_gpu_node(const std::string& path, const std::string& value) {
  auto try_write = [&]() {
    std::ofstream out(path);
    if (!out) return false;
    out << value << '\n';
    out.flush();
    return static_cast<bool>(out);
  };
  if (try_write()) return true;
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0) return false;
  const mode_t old = st.st_mode & 07777;
  if (::chmod(path.c_str(), 0644) != 0) return false;
  const bool ok = try_write();
  ::chmod(path.c_str(), old);
  return ok;
}
}  // namespace

bool GpuCapExecutor::pwrlevel_needs(long cap_hz) const {
  if (dry_run_ || !gpu_.valid) return false;
  const long want = gpu_pwrlevel_for(gpu_, cap_hz);
  if (want < 0) return false;
  const long cur = read_long_file(gpu_.max_pwrlevel_path, -1);
  return cur != want;
}

bool GpuCapExecutor::write(long value, long current) {
  if (value <= 0) {
    ++error_count_;
    return false;
  }
  if (!gpu_.valid || gpu_.max_path.empty()) {
    ++error_count_;
    return false;
  }
  // 先收紧档位再设频率：kgsl 有两套上限，max_gpuclk 只对「软件选频」生效，
  // 真正的天花板是 max_pwrlevel（0 = 最高档）。只写频率的话 perfd 会按
  // pwrlevel=0 立刻把频率顶回最高档 —— 用户看到的就是「配置的 GPU 上限没生效」。
  // 档位索引 = 目标频率在降序频率表里的位置。这里不能受下面的 current==value
  // 短路影响：频率可能没变而档位被系统放开。
  // dry-run 契约：只算不写。原先这段在 dry_run_ 判断之前，--dry-run 会真的改设备档位。
  if (!dry_run_ && !gpu_.max_pwrlevel_path.empty() && !gpu_.freqs.empty()) {
    const long level = gpu_pwrlevel_for(gpu_, value);
    if (level >= 0 && read_long_file(gpu_.max_pwrlevel_path, -1) != level) {
      if (!write_gpu_node(gpu_.max_pwrlevel_path, std::to_string(level))) {
        ++error_count_;
        if (err_logged_ != value) {
          err_logged_ = value;
          Logger::instance().warn("GPU 档位写入失败 " + gpu_.max_pwrlevel_path + "=" +
                                  std::to_string(level));
        }
        return false;
      }
    }
  }
  if (current > 0 && current == value) {
    ++skip_count_;
    return true;
  }
  if (dry_run_) {
    ++write_count_;
    Logger::instance().info("dry-run: GPU 写入 " + gpu_.max_path + "=" + std::to_string(value));
    return true;
  }
  // MHz 节点（/sys/kernel/gpu/gpu_max_clock）要除以 1e6
  const long raw = gpu_.max_is_mhz ? (value / 1000000L) : value;
  const bool ok = write_gpu_node(gpu_.max_path, std::to_string(raw));
  if (!ok) {
    ++error_count_;
    if (err_logged_ != value) {
      err_logged_ = value;
      Logger::instance().warn("GPU 上限写入失败 " + gpu_.max_path + "=" + std::to_string(raw));
    }
    return false;
  }
  ++write_count_;
  gpu_.current_max = value;
  return true;
}

long read_gpu_max_hz(const GpuDevice& gpu) {
  if (gpu.max_path.empty()) return 0;
  const long raw = read_long_file(gpu.max_path, 0);
  if (raw <= 0) return 0;
  return gpu.max_is_mhz ? raw * 1000000L : raw;
}

bool GpuCapExecutor::apply(long cap_hz, long current_hz) { return write(cap_hz, current_hz); }

bool GpuCapExecutor::restore(long original_hz) { return write(original_hz, 0); }

// ── GPU 下限巡检 ───────────────────────────────────────────────────────────
const char* GpuMinPatrol::status_text() const {
  if (backoff_ <= 1) return "正常";
  if (backoff_ >= 6) return "退避(6周期)";
  return backoff_ == 2 ? "退避(2周期)" : "退避(4周期)";
}

bool GpuMinPatrol::write_floor(const GpuDevice& gpu, long target_hz) {
  if (gpu.min_path.empty() || target_hz <= 0) return false;
  const long want = gpu.min_is_mhz ? std::max<long>(1, target_hz / 1000000)
                                   : target_hz;
  if (dry_run_) {
    Logger::instance().info("dry-run: GPU_MIN 压回 " + gpu.min_path + "=" + std::to_string(want));
    return true;
  }
  std::ofstream out(gpu.min_path);
  if (!out) return false;
  out << want << '\n';
  return static_cast<bool>(out);
}

void GpuMinPatrol::flush_summary(long /*now_ms*/) {
  if (sum_ > 0) {
    Logger::instance().info("GPU_MIN 压回汇总: " + std::to_string(sum_) + " 次/10min");
  }
  sum_ = 0;
}

bool GpuMinPatrol::tick(const GpuDevice& gpu, long now_ms) {
  if (gpu.min_path.empty() || gpu.hardware_min <= 0) return false;
  if (skip_ > 0) { --skip_; return false; }

  const long raw = read_long_file(gpu.min_path, 0);
  if (raw <= 0) return false;
  const long cur = gpu.min_is_mhz ? raw * 1000000 : raw;

  // 距上次压回超过窗口 → 说明系统不再抬了，退出退避
  if (hits_ > 0 && now_ms - last_ts_ >= kWindowMs) reset();

  // 压回基准：优先用模块启动时读到的下限（厂商默认值），没有才退回硬件最低频。
  // 只认 hardware_min 会把下面的硬件最低档当成目标，比用户/厂商原本的下限还低。
  const long floor = gpu.original_min > 0 ? gpu.original_min : gpu.hardware_min;
  if (cur <= floor) return false;              // 已在下限以内，不用动
  if (!write_floor(gpu, floor)) return false;

  ++hits_;
  last_ts_ = now_ms;
  // 连续压回 4 次起退避：4→2 周期，5→4 周期，6+→6 周期
  long nb = 1;
  if (hits_ >= 6) nb = 6;
  else if (hits_ == 5) nb = 4;
  else if (hits_ == 4) nb = 2;
  if (nb != backoff_) {
    backoff_ = nb;
    if (nb > 1) Logger::instance().info("GPU_MIN 退避: 间隔=" + std::to_string(nb) + " 周期");
  }
  skip_ = backoff_ - 1;

  if (hits_ > 1) {
    // 连续压回只记首条完整日志，其余每 10 分钟汇总一条，避免刷屏
    if (sum_ == 0) sum_ts_ = now_ms;
    ++sum_;
    if (now_ms - sum_ts_ >= kWindowMs) flush_summary(now_ms);
    return true;
  }
  const long raw_after = read_long_file(gpu.min_path, 0);
  const long after = gpu.min_is_mhz ? raw_after * 1000000 : raw_after;
  if (raw_after > 0 && after < cur) {
    Logger::instance().info("RESTORE GPU_MIN Boost: raw=" + std::to_string(raw) +
                            " normalized=" + std::to_string(cur) + "Hz -> target=" +
                            std::to_string(floor) + "Hz");
  }
  return true;
}

void GpuMinPatrol::reset() {
  if (backoff_ > 1) Logger::instance().info("GPU_MIN 退避结束");
  flush_summary(mono_ms());
  hits_ = 0;
  backoff_ = 1;
  skip_ = 0;
}

}  // namespace powerd
