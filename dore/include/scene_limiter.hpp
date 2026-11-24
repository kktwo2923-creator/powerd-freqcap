#pragma once
#include <map>
#include <set>
#include <string>
#include <vector>
#include "sampler.hpp"
namespace powerd {
enum class SceneKind { kStatic, kCamera, kNavigation, kReading, kSocial, kMusic, kMedia, kInteractive };
const char* scene_kind_name(SceneKind);
// 旧接口：仅按包名子串猜（保留给单测与无名单时的兜底）
SceneKind classify_scene(const std::string& package_name);
// 场景包名名单：SCENE_*_PKGS 解析结果。名单非空时优先按名单精确匹配。
struct ScenePackages {
  std::set<std::string> camera, navigation, reading, social, music, media;
  bool empty() const {
    return camera.empty() && navigation.empty() && reading.empty() &&
           social.empty() && music.empty() && media.empty();
  }
};
// 按名单解析一行空格分隔的包名列表（与 WebUI/APP 的写法一致）
std::set<std::string> parse_pkg_list(const std::string& value);
struct SceneLimiterParams {
 bool enabled=true; int static_pct=50,camera_pct=80,navigation_pct=65,reading_pct=45,social_pct=55,music_pct=40,media_pct=60,interactive_pct=75;
 // ---- P1：按簇分档（0 = 该簇不额外限制，用场景百分比）----
 // 上限取 min(场景百分比, 簇档位)，见 SceneLimiter::recompute
 int prime_pct=0, mid_pct=0, little_pct=0;
 // ---- P1：作用域（Scene limiter.conf 的 limiters_in_apps / limiters_in_games）----
 bool in_apps=true, in_games=false;
 // ---- P1：负载动态收紧（像 Scene 一样按负载连续压/放，而不是写死一个百分比）----
 bool dyn=true;
 int dyn_high=85;        // 负载 ≥ 该值 -> 收紧 dyn_step%
 int dyn_low=45;         // 负载 ≤ 该值 -> 放松 dyn_step%
 int dyn_step=5;         // 每次调整的百分点
 int dyn_floor_pct=25;   // 收紧下限（不会压到这个百分比以下）
 int dyn_interval_ms=1000;  // 调整间隔
 int stat_method=1;      // 1=/proc/stat 2=/proc/schedstat 3=perf（采样器由 main 选）
 int min_dwell_sec=4,big_offset=0,top_shave=0; bool top_shave_protect_prime=true;
};
struct SceneCap { std::string policy; long cap=0; int pct=100; bool active=false; bool changed=false; };
class SceneLimiter {
 public:
  void configure(const SceneLimiterParams& p){p_=p;}
  // 熄屏状态：SCENE_STATIC_PCT 只在熄屏时生效（APP 里这项叫「息屏上限」）
  void set_screen_off(bool v){if(v!=screen_off_){screen_off_=v;recompute();}}
  bool screen_off() const{return screen_off_;}
  // 场景包名名单：设置后优先按名单判定，名单为空才退回子串启发式
  void set_packages(const ScenePackages& sp);
  const ScenePackages& packages() const{return sp_;}
  SceneKind classify(const std::string& package_name) const;
  void init_policies(const std::vector<CpuPolicy>& ps);
  // Update foreground package. static applies immediately; other scenes after dwell.
  void observe(const std::string& package_name,long now_ms);
  std::vector<SceneCap> caps() const;
  SceneKind scene() const{return active_scene_;} const std::string& package() const{return active_package_;}
  bool active() const{return p_.enabled && active_scene_!=SceneKind::kStatic;}
  int active_pct() const;
  int prime_index() const{return prime_;}

  // ---- P1 ----
  // 作用域：游戏态是否参与（不在作用域内时 caps() 一律 100%，等于不限制）
  void set_in_game(bool v){if(v!=in_game_){in_game_=v;recompute();}}
  bool in_game() const{return in_game_;}
  // 每轮喂负载：按 SCENE_DYN_* 做动态收紧/放松（节流 dyn_interval_ms）
  void update_load(const CpuUtilSampler& sampler, long now_ms);
  int dyn_offset(int idx) const{return idx>=0&&idx<static_cast<int>(dyn_off_.size())?dyn_off_[idx]:0;}
  int load_of(int idx) const{return idx>=0&&idx<static_cast<int>(load_.size())?load_[idx]:-1;}
  void reset();
 private:
  SceneLimiterParams p_; ScenePackages sp_; std::vector<CpuPolicy> policies_; std::vector<SceneCap> caps_; SceneKind pending_=SceneKind::kStatic,active_scene_=SceneKind::kStatic; std::string pending_package_,active_package_; long pending_since_=-1; int prime_=-1; bool screen_off_=false;
  int pct(SceneKind) const; long snap(const CpuPolicy&,long) const; void recompute();
 std::vector<int> load_, dyn_off_; long dyn_ms_=-1; bool in_game_=false; int little_=-1;
};
}
