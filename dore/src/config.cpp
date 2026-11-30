#include "config.hpp"

#include <cctype>
#include <fstream>
#include <sstream>

#include "logger.hpp"

namespace powerd {
namespace {

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::string upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

bool parse_config_line(const std::string& line, std::string* key, std::string* value) {
  std::string s = trim(line);
  if (s.empty()) return false;
  if (s[0] == '#' || s[0] == ';') return false;

  size_t eq = s.find('=');
  if (eq == std::string::npos) return false;

  std::string k = trim(s.substr(0, eq));
  std::string v = trim(s.substr(eq + 1));
  if (k.empty()) return false;

  // 去掉可能存在的引号
  if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') ||
                        (v.front() == '\'' && v.back() == '\''))) {
    v = v.substr(1, v.size() - 2);
  }
  // 去掉行尾注释（值中不含 # 时）
  size_t hash = v.find('#');
  if (hash != std::string::npos) v = trim(v.substr(0, hash));
  // 值中的空格保留（例如白名单列表）

  if (key) *key = k;
  if (value) *value = v;
  return true;
}

void ConfigLoader::load_defaults() {
  // v1.2.5 默认值
  kv_["AUX_ENABLED"] = "1";
  kv_["AUX_UP"] = "70";
  kv_["AUX_DOWN"] = "40";
  kv_["AUX_FLOOR"] = "30";
  kv_["AUX_STEP_UP"] = "1";
  // v1.2.6 APP/WebUI compatibility keys.
  kv_["LIMIT_MODE"] = "basic";   // off / basic / advanced / scene(=频率接管)
  // 频率接管（LIMIT_MODE=scene）：引擎同时写每簇 scaling_min_freq 与 scaling_max_freq
  // （用户说的「动态调频」；AUX 是辅助调速器，只搬上限）。
  kv_["TAKEOVER_MIN_PCT"] = "0";           // 窗口下限百分比，0 = 只用 profile 的每簇下限
  kv_["TAKEOVER_MIN_STEP_PCT"] = "4";      // min 变化小于 hw_max 的该百分比就不写
  kv_["TAKEOVER_MIN_DWELL_SEC"] = "3";     // 同一簇两次 min 写入的最小间隔
  kv_["TAKEOVER_MIN_FLOOR_ONLY"] = "0";    // 1 = 连自己写过的 min 也只抬不压
  kv_["TAKEOVER_LOAD_MIN"] = "1";          // 1 = 窗口下限随负载在 [地板, 上限] 之间爬
  // 1 = 窗口下限按负载在 [地板, 上限] 之间线性爬（Scene 的行为：重载时把下限顶上去）
  kv_["TAKEOVER_WRITE_MIN"] = "0";         // 0 = 只接管 max（默认）；1 = 连 min 一起接管
  kv_["INTERVAL"] = "3";
  kv_["FENGCHI_DETECT_SEC"] = "1";
  kv_["CPU_PCT_BIG"] = "55";
  kv_["CPU_PCT_MID2"] = "50";
  kv_["CPU_PCT_MID"] = "48";
  kv_["CPU_PCT_LITTLE"] = "60";
  kv_["GPU_PCT"] = "38";
  kv_["GPU_BOOST_CONTROL"] = "1";
  kv_["GPU_CEIL_ONLY"] = "1";   // GPU 上限只压不抬（尊重厂商热降频）
  kv_["CPU_GOVERNOR"] = "";
  kv_["LOG_FILE"] = "";
  kv_["HW_CAPS"] = "";
  kv_["HW_GPU_MAX"] = "";
  kv_["TOP_SHAVE"] = "0";
  kv_["TOP_SHAVE_PROTECT_PRIME"] = "1";
  kv_["SCENE_NAV_PCT"] = "65";
  kv_["SCENE_MEDIA_PKGS"] = "";
  kv_["SCENE_MUSIC_PKGS"] = "";
  kv_["SCENE_SOCIAL_PKGS"] = "";
  kv_["SCENE_READING_PKGS"] = "";
  kv_["SCENE_NAV_PKGS"] = "";
  // 兼容旧键名：引擎先读 SCENE_NAV_PKGS，兜底读这个
  kv_["SCENE_NAVIGATION_PKGS"] = "";
  // 快照账本路径（不设则用 <conf>.originals）
  kv_["ORIG_LEDGER"] = "";
  // 0 = 原始上限基线用硬件最高（防 ratchet）；1 = 用节点当前值（旧语义）
  kv_["ORIG_FROM_NODE"] = "0";
  kv_["SCENE_CAMERA_PKGS"] = "";
  kv_["PROFILE_AUTO"] = "1";      // 按 SoC 自动加载 profiles/<SoC>.toml 基线
  kv_["PROFILE_DIR"] = "";        // 空 = <模块目录>/profiles
  kv_["PROFILE_GOV_PARAMS"] = "1";
  // 甜点档自适应（学中间/性能簇的上限百分比）
  kv_["PROFILE_SELF_CALIBRATE"] = "1";
  kv_["PROFILE_CAL_INTERVAL_SEC"] = "300";
  kv_["PROFILE_CAL_STEP"] = "2";
  kv_["PROFILE_CAL_MIN_PCT"] = "50";
  kv_["PROFILE_CAL_MAX_PCT"] = "90";
  kv_["PROFILE_CAL_HOT_C"] = "75";
  kv_["PROFILE_CAL_PINNED_RATIO"] = "60"; // 是否把 profile 里的 target_loads/hispeed_freq/rate_limit 写进调速器节点
  // ENGINE 由 powerd.sh 分发器消费，C++ 引擎不读它。这里只是登记进白名单，
  // 否则每次启动都会打一行「忽略白名单外配置键 ENGINE」的警告刷日志。
  kv_["ENGINE"] = "bin";
  kv_["GOV_TUNE_ENABLED"] = "0";  // 内核调速器参数总开关，默认关闭
  kv_["GOV_P_POLICY0_UP_THRESHOLD"] = "98";
  kv_["GOV_P_POLICY0_DOWN_THRESHOLD"] = "55";
  kv_["GOV_P_POLICY0_FREQ_STEP"] = "1";
  kv_["GOV_P_POLICY0_SAMPLING_RATE"] = "25000";
  kv_["GOV_P_POLICY0_IGNORE_NICE_LOAD"] = "1";
  kv_["GOV_P_POLICY6_UP_THRESHOLD"] = "98";
  kv_["GOV_P_POLICY6_DOWN_THRESHOLD"] = "55";
  kv_["GOV_P_POLICY6_FREQ_STEP"] = "1";
  kv_["GOV_P_POLICY6_SAMPLING_RATE"] = "25000";
  kv_["GOV_P_POLICY6_IGNORE_NICE_LOAD"] = "1";
  kv_["AUX_STEP_DOWN"] = "1";
  kv_["AUX_HYST"] = "0";
  kv_["AUX_PRIME_BIAS"] = "5";
  kv_["AUX_TEMP_C"] = "0";
  kv_["AUX_SAMPLE_MS"] = "2000";
  // v1.2.5 aliases retained for shell-config compatibility.
  kv_["AUX_SAMPLE_SEC"] = "2";
  kv_["AUX_MIN_DWELL"] = "4";
  kv_["AUX_MIN_DWELL_SEC"] = "4";
  kv_["POWERD_DRY_RUN"] = "0";
  kv_["POWERD_LOG_LEVEL"] = "info";
  kv_["POWERD_CPUBUS_ROOT"] = "/sys/devices/system/cpu/cpufreq";
  kv_["POWERD_PROC_STAT"] = "/proc/stat";
  kv_["POWERD_WHITELIST_APPS"] = "";
  kv_["POWERD_FENGCHI_GOVERNORS"] = "fengchi,fas_rsv,fengchi_v2";
  kv_["GAME_TAKEOVER"] = "auto";
  kv_["GAME_EXIT_GRACE_SEC"] = "3";
  // 熄屏宽限：游戏态熄屏后仍保留性能档的秒数（AZenith grace_period 的等价物），
  // 防止锁屏/短按电源一抖就掉回日用档、亮屏再冲高（一次掉帧）。
  kv_["SCREEN_OFF_GRACE_SEC"] = "10";
  // 后台续命时限：焦点离开游戏后，最多再算多少秒游戏态（0 = 不限，旧行为）。
  // 开了 GAME_KEEP_BG 时建议设 30（对齐 AZenith dropforeground），
  // 防止游戏挂后台、进程没被 cached，把整机永久锁在游戏档。
  kv_["GAME_BG_GRACE_SEC"] = "0";
  // 预测式温控：把「实测温度 + 斜率 × N 秒」喂给 AUX/FAS 的温控门限，
  // 提前降档而不是撞到阈值才降（0 = 关闭，退化为旧行为）。
  kv_["THERMAL_PREDICT_SEC"] = "15";
  kv_["THERMAL_PREDICT_MAX_C"] = "8.0";
  // 负载/充电偏置（℃）：100% 负载额外抬 THERMAL_LOAD_BIAS_C，充电额外抬 CHARGE_BIAS_C
  kv_["THERMAL_LOAD_BIAS_C"] = "2.0";
  kv_["THERMAL_CHARGE_BIAS_C"] = "1.0";
  // 前台探测间隔（ms）：游戏态放宽可以减少对 system_server 的打扰
  kv_["FG_PROBE_MS"] = "1000";
  kv_["FG_PROBE_GAME_MS"] = "2000";
  kv_["FG_CPUSET_PROBE_MS"] = "300";
  kv_["FG_CPUSET_GAME_PROBE_MS"] = "600";
  // 熄屏且非游戏时的采样周期（ms）：放慢采样省电，亮屏/进游戏立刻恢复
  kv_["IDLE_SAMPLE_MS"] = "5000";
  // 游戏态兜底判定：小窗/分屏/画中画下焦点被抢走，但游戏窗口仍可见或进程还在后台跑，
  // 这两种情况继续算游戏态，避免开个小窗就恢复限频。
  kv_["GAME_KEEP_VISIBLE"] = "1";
  // 后台保活默认关闭：游戏退到后台/退出后进程往往还活着，adj 可能长期偏低，
  // 一旦按「进程还在」续命就会永远退不出游戏态（限频失效、频率锁在最高）。
  // 小窗/分屏的需求由 GAME_KEEP_VISIBLE 覆盖，不需要这个。
  kv_["GAME_KEEP_BG"] = "0";
  kv_["GAME_BG_OOM_MAX"] = "200";
  kv_["GAME_BG_IGNORE"] = "com.oplus.games";
  kv_["FAS_NO_FRAME_TIMEOUT_SEC"] = "10";
  kv_["GAMES_FILE"] = "games.txt";
  kv_["GAMES"] = "";
  kv_["FAS_BIN"] = "fas-rs";
  kv_["FAS_RUN_DIR"] = "run/fas";
  kv_["FAS_GAME_CAP_PCT"] = "100";
  kv_["FAS_DRY_RUN"] = "1";
  kv_["FAS_TARGET_FPS"] = "0";
  kv_["FAS_MARGIN_FPS"] = "0";
  kv_["FAS_TEMP_C"] = "0";
  kv_["FAS_STEP_UP"] = "1";
  kv_["FAS_STEP_DOWN"] = "1";
  kv_["FAS_HYST"] = "10";
  kv_["FAS_PRIME_BIAS"] = "0";
  kv_["FAS_MIN_DWELL_SEC"] = "4";
  kv_["FAS_MODE"] = "";
  // FAS 由 APP/WebUI 的开关（FAS_CONTROL_ENABLED）控制，引擎默认关：
  // 没配置这一项时不要擅自接管游戏态频率。
  kv_["FAS_CONTROL_ENABLED"] = "0";
  kv_["FAS_LOAD_UP"] = "70";
  kv_["FAS_LOAD_DOWN"] = "40";
  kv_["FAS_FLOOR"] = "30";
  kv_["FAS_SAMPLE_MS"] = "2000";
  // ---- FAS 帧时间闭环（P0：对齐 fas-rs 4.9.1 controll.rs）----
  // 目标帧率档位（升序，逗号分隔；空 = 用 FAS_TARGET_FPS 单值）
  kv_["FAS_TARGET_FPS_LEVELS"] = "";
  kv_["FAS_KP"] = "0.0003";
  kv_["FAS_MARGIN_BASE"] = "0";
  kv_["FAS_UTIL_LOW"] = "0.10";
  kv_["FAS_UTIL_MID"] = "0.55";
  kv_["FAS_UTIL_HIGH"] = "0.65";
  kv_["FAS_UTIL_GATE"] = "1";
  kv_["FAS_UTIL_REF"] = "0.5";
  kv_["FAS_TEMP_STEP"] = "0.1";
  kv_["FAS_TEMP_OFFSET_MIN"] = "-3";
  kv_["FAS_UTIL_OFFSET_MIN"] = "-3";
  kv_["FAS_OFFSET_UPDATE_MS"] = "1000";
  kv_["FAS_JANK_MS"] = "1000";
  kv_["FAS_JANK_FPS_TOL"] = "2";
  kv_["FAS_IDLE_FPS"] = "0";
  kv_["FAS_CTRL_INTERVAL_MS"] = "0";
  kv_["FAS_CLUSTER_SPREAD_MHZ"] = "100";
  kv_["FAS_LOCK_MIN_MAX"] = "0";
  // ---- P1：Scene 限频矩阵（作用域 / 每簇分档 / 负载动态收紧 / 统计方式）----
  kv_["SCENE_PRIME_PCT"] = "0";
  kv_["SCENE_MID_PCT"] = "0";
  kv_["SCENE_LITTLE_PCT"] = "0";
  kv_["SCENE_LIMIT_IN_APPS"] = "1";
  kv_["SCENE_LIMIT_IN_GAMES"] = "0";
  kv_["SCENE_DYN"] = "1";
  kv_["SCENE_DYN_HIGH"] = "85";
  kv_["SCENE_DYN_LOW"] = "45";
  kv_["SCENE_DYN_STEP"] = "5";
  kv_["SCENE_DYN_FLOOR_PCT"] = "25";
  kv_["SCENE_DYN_INTERVAL_MS"] = "1000";
  kv_["SCENE_STAT_METHOD"] = "1";
  kv_["POWERD_SCHEDSTAT"] = "/proc/schedstat";
  // ---- 基线内核参数（[BASELINE_INIT]）----
  kv_["BASELINE_INIT_ENABLE"] = "0";
  kv_["BASELINE_INIT_FILE"] = "profiles/baseline_init.conf";
  kv_["BASELINE_INIT_ALLOW_SYS"] = "0";
  kv_["BASELINE_INIT_RESTORE"] = "1";
  // ---- P2：前台/窗口栈侦测（daemon 自己读，不依赖无障碍）----
  // v2（对齐 Kin v1.1b）：默认不再执行 dumpsys —— 游戏全屏时 WindowManager
  // 的 binder 会进 D 态，timeout/pclose 都救不了，会把主循环永久堵死。
  // 前台来源改为：推送 run/app_state → top-app cpuset → last_good 存活。
  kv_["FG_BACKEND"] = "auto";       // auto/cpuset = 不跑 dumpsys；dumpsys = 显式开启
  kv_["FG_DUMPSYS"] = "0";          // 兼容旧配置的逃生门，1 等价 FG_BACKEND=dumpsys
  kv_["FG_PUSH_TTL_MS"] = "6000";   // App 推送有效期（3×2s 心跳）
  kv_["FG_CPUSET_TTL_MS"] = "300";  // cpuset 快路径缓存（空结果也缓存）
  kv_["FG_LASTGOOD_SEC"] = "2";     // cpuset 读空时用上一个前台，要求进程存活
  // cpuset 路径：空 = 自动探测（/dev/cpuset/top-app → /sys/fs/cgroup/top-app →
  // foreground 组）。特殊 ROM / 测试可显式指定，避免硬编码路径读空后误判无前台。
  kv_["FG_CPUSET_DIR"] = "";
  kv_["FG_CPUSET_PROCS"] = "";
  kv_["FG_CPUSET_TASKS"] = "";
  kv_["FG_PROC_ROOT"] = "/proc";
  kv_["FG_IGNORE_PKGS"] = "com.oplus.games";
  kv_["FG_IME_PKGS"] = "";
  kv_["FG_FREEFORM_GUARD"] = "0";   // 与随包 powerd.conf 一致；1=小窗时暂停 FAS（需 dumpsys）
  kv_["FG_MIN_AREA_PCT"] = "35";
  kv_["FG_LANDSCAPE_MIN_PCT"] = "50";
  // ---- P5：AUX 动态调频（min/max 联动 + 速率限制）----
  kv_["AUX_DYN_MIN"] = "0";
  kv_["AUX_MIN_RATIO"] = "60";
  kv_["AUX_MIN_RATIO_PRIME"] = "50";
  kv_["AUX_MIN_RATIO_MID"] = "60";
  kv_["AUX_MIN_RATIO_LITTLE"] = "70";
  kv_["AUX_RAMP_UP_MHZ"] = "600";
  kv_["AUX_RAMP_DOWN_MHZ"] = "300";
  // ---- 对齐 Scene 的 AUX：负载 -> 封顶百分比（连续映射）+ 实战护栏 ----
  kv_["AUX_MODE"] = "scene";
  kv_["AUX_LOAD_LOW"] = "35";
  kv_["AUX_LOAD_MID"] = "60";
  kv_["AUX_LOAD_HIGH"] = "85";
  kv_["AUX_PCT_LOW"] = "45";
  kv_["AUX_PCT_MID"] = "70";
  kv_["AUX_PCT_HIGH"] = "100";
  kv_["AUX_MIN_FLOOR_ONLY"] = "1";
  kv_["AUX_GOV_GUARD"] = "1";
  // ---- Scene 层（前台场景感知封顶）----
  kv_["SCENE_ENABLED"] = "1";
  kv_["SCENE_STATIC_PCT"] = "100";
  kv_["SCENE_CAMERA_PCT"] = "80";
  kv_["SCENE_NAVIGATION_PCT"] = "65";
  // APP uses the legacy SCENE_NAV_PCT spelling; keep both aliases.
  kv_["SCENE_NAV_PCT"] = "65";
  kv_["SCENE_READING_PCT"] = "45";
  kv_["SCENE_SOCIAL_PCT"] = "55";
  kv_["SCENE_MUSIC_PCT"] = "40";
  kv_["SCENE_MEDIA_PCT"] = "60";
  kv_["SCENE_INTERACTIVE_PCT"] = "75";
  kv_["SCENE_MIN_DWELL_SEC"] = "4";
  kv_["SCENE_BIG_OFFSET"] = "0";
  kv_["SCENE_TOP_SHAVE"] = "0";
  kv_["SCENE_TOP_SHAVE_PROTECT_PRIME"] = "1";
  // ---- 六态智能模式 ----
  kv_["STRATEGY"] = "dynamic";
  kv_["SMART_HEAVY_LOAD"] = "85";
  kv_["SMART_BAL_LOAD"] = "60";
  kv_["SMART_TEMP_HIGH_C"] = "75";
  kv_["SMART_ALPHA"] = "0";
  kv_["SMART_LEARN"] = "1";
  kv_["SMART_LEARN_RATE"] = "6";
  kv_["SMART_ALPHA_MIN"] = "-8";
  kv_["SMART_ALPHA_MAX"] = "8";
  kv_["SMART_PCT_BIG"] = "0";
  kv_["SMART_PCT_MID2"] = "0";
  kv_["SMART_PCT_MID"] = "0";
  kv_["SMART_PCT_LITTLE"] = "0";
  kv_["SMART_PCT_GPU"] = "0";
  kv_["SMART_GAME_HINT"] = "1";
  kv_["POWERD_ENGINE"] = "cpp";
  kv_["POWERD_TICK_MS"] = "250";
  kv_["POWERD_WRITE_DEADBAND"] = "1";
}

bool ConfigLoader::load_file(const std::string& path, std::string* err) {
  std::ifstream in(path);
  if (!in) {
    if (err) *err = "cannot open config: " + path;
    Logger::instance().warn("配置文件打开失败: " + path + "（使用默认值）");
    return false;
  }
  std::string line;
  int lineno = 0;
  int applied = 0;
  while (std::getline(in, line)) {
    ++lineno;
    std::string k, v;
    if (!parse_config_line(line, &k, &v)) continue;
    // 白名单：仅允许内置默认键（GOV_P_<policy>_<param> 例外：policy 名由设备决定）
    if (!key_allowed(k)) {
      Logger::instance().warn("忽略白名单外配置键 " + k + "（第 " + std::to_string(lineno) + " 行）");
      continue;
    }
    kv_[k] = v;
    ++applied;
  }
  Logger::instance().info("已加载配置 " + path + "，有效条目 " + std::to_string(applied));
  return true;
}

bool ConfigLoader::apply_override(const std::string& kv, std::string* err) {
  std::string k, v;
  if (!parse_config_line(kv, &k, &v)) {
    if (err) *err = "invalid override: " + kv;
    return false;
  }
  if (!key_allowed(k)) {
    if (err) *err = "key not in whitelist: " + k;
    return false;
  }
  kv_[k] = v;
  return true;
}

bool ConfigLoader::has(const std::string& key) const { return kv_.find(key) != kv_.end(); }

// GOV_P_<policy>_<param>：policy 名随设备变化，无法在默认值里枚举，按前缀放行
bool ConfigLoader::key_allowed(const std::string& key) const {
  if (kv_.find(key) != kv_.end()) return true;
  return key.rfind("GOV_P_", 0) == 0;
}

std::string ConfigLoader::get_str(const std::string& key, const std::string& def) const {
  auto it = kv_.find(key);
  return it == kv_.end() ? def : it->second;
}

long ConfigLoader::get_long(const std::string& key, long def) const {
  auto it = kv_.find(key);
  if (it == kv_.end()) return def;
  try {
    size_t idx = 0;
    long r = std::stol(it->second, &idx);
    if (idx == 0) return def;
    return r;
  } catch (...) {
    return def;
  }
}

double ConfigLoader::get_double(const std::string& key, double def) const {
  auto it = kv_.find(key);
  if (it == kv_.end()) return def;
  try {
    size_t idx = 0;
    double r = std::stod(it->second, &idx);
    if (idx == 0) return def;
    return r;
  } catch (...) {
    return def;
  }
}

bool ConfigLoader::get_bool(const std::string& key, bool def) const {
  auto it = kv_.find(key);
  if (it == kv_.end()) return def;
  std::string v = upper(trim(it->second));
  if (v == "1" || v == "TRUE" || v == "YES" || v == "ON" || v == "ENABLE" || v == "ENABLED")
    return true;
  if (v == "0" || v == "FALSE" || v == "NO" || v == "OFF" || v == "DISABLE" ||
      v == "DISABLED")
    return false;
  return def;
}

}  // namespace powerd
