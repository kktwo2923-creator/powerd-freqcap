#include "scene_limiter.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
namespace powerd {
const char* scene_kind_name(SceneKind s){switch(s){case SceneKind::kCamera:return "camera";case SceneKind::kNavigation:return "navigation";case SceneKind::kReading:return "reading";case SceneKind::kSocial:return "social";case SceneKind::kMusic:return "music";case SceneKind::kMedia:return "media";case SceneKind::kInteractive:return "interactive";default:return "static";}}
// 子串启发式：只在场景名单为空时兜底（名单是 WebUI/APP 里用户配的权威来源）
SceneKind classify_scene(const std::string& x){std::string s=x;for(char& c:s)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));if(s.empty())return SceneKind::kStatic;if(s.find("camera")!=std::string::npos||s.find("gallery")!=std::string::npos)return SceneKind::kCamera;if(s.find("map")!=std::string::npos||s.find("nav")!=std::string::npos)return SceneKind::kNavigation;if(s.find("reader")!=std::string::npos||s.find("read")!=std::string::npos||s.find("book")!=std::string::npos)return SceneKind::kReading;if(s.find("music")!=std::string::npos||s.find("audio")!=std::string::npos)return SceneKind::kMusic;if(s.find("video")!=std::string::npos||s.find("media")!=std::string::npos||s.find("netflix")!=std::string::npos)return SceneKind::kMedia;if(s.find("game")!=std::string::npos||s.find("benchmark")!=std::string::npos)return SceneKind::kInteractive;if(s.find("social")!=std::string::npos||s.find("chat")!=std::string::npos||s.find("messag")!=std::string::npos||s.find("weibo")!=std::string::npos)return SceneKind::kSocial;return SceneKind::kStatic;}
// 包名列表：空格分隔（与 SCENE_*_PKGS 的存储格式一致），顺带兼容逗号
std::set<std::string> parse_pkg_list(const std::string& value){
  std::set<std::string> out; std::string cur;
  for (char ch : value) {
    if (ch==' '||ch=='\t'||ch=='\r'||ch=='\n'||ch==',') {
      if (!cur.empty()) { out.insert(cur); cur.clear(); }
    } else { cur+=ch; }
  }
  if (!cur.empty()) out.insert(cur);
  return out;
}
void SceneLimiter::set_packages(const ScenePackages& sp){sp_=sp;recompute();}
// 名单命中优先；全部名单为空时退回子串启发式，保证老配置不会突然全部失效
SceneKind SceneLimiter::classify(const std::string& pkg) const{
  if (pkg.empty()) return SceneKind::kStatic;
  if (!sp_.empty()) {
    if (sp_.camera.count(pkg)) return SceneKind::kCamera;
    if (sp_.navigation.count(pkg)) return SceneKind::kNavigation;
    if (sp_.reading.count(pkg)) return SceneKind::kReading;
    if (sp_.social.count(pkg)) return SceneKind::kSocial;
    if (sp_.music.count(pkg)) return SceneKind::kMusic;
    if (sp_.media.count(pkg)) return SceneKind::kMedia;
    return SceneKind::kStatic;
  }
  return classify_scene(pkg);
}
int SceneLimiter::pct(SceneKind s)const{switch(s){case SceneKind::kCamera:return p_.camera_pct;case SceneKind::kNavigation:return p_.navigation_pct;case SceneKind::kReading:return p_.reading_pct;case SceneKind::kSocial:return p_.social_pct;case SceneKind::kMusic:return p_.music_pct;case SceneKind::kMedia:return p_.media_pct;case SceneKind::kInteractive:return p_.interactive_pct;default:return p_.static_pct;}}
void SceneLimiter::init_policies(const std::vector<CpuPolicy>& ps){
  policies_=ps; prime_=-1; little_=-1;
  long top=0, low=-1;
  for(size_t i=0;i<policies_.size();++i){
    if(policies_[i].hardware_max>top){top=policies_[i].hardware_max;prime_=static_cast<int>(i);}
    if(low<0||policies_[i].hardware_max<low){low=policies_[i].hardware_max;little_=static_cast<int>(i);}
  }
  load_.assign(policies_.size(),-1);
  dyn_off_.assign(policies_.size(),0);
  dyn_ms_=-1;
  recompute();
}
// 向下吸附：取不超过 v 的最高频点。原来取"最近邻"，配置 70% 可能吸附到 85% 的频点，
// 与 compute_daily_caps() 的向下取语义不一致，实际上限会高于用户配置。
long SceneLimiter::snap(const CpuPolicy& p,long v)const{if(p.freqs.empty())return v;long best=0;for(long f:p.freqs)if(f<=v&&f>best)best=f;return best>0?best:p.freqs.back();}
void SceneLimiter::recompute(){
  caps_.clear();
  int q=100;
  if(p_.enabled){
    q=(active_scene_!=SceneKind::kStatic)
        ? std::max(0,std::min(100,pct(active_scene_)))
        : (screen_off_?std::max(0,std::min(100,p_.static_pct)):100);
  }
  // 作用域：Scene 的 limiters_in_apps / limiters_in_games。不在作用域内 -> 不限制。
  const bool scope_ok = in_game_ ? p_.in_games : p_.in_apps;
  for(size_t i=0;i<policies_.size();++i){
    const auto& p=policies_[i];
    const int idx=static_cast<int>(i);
    int eff=q;
    // 每簇档位：min(场景百分比, 簇上限)。簇上限是"这个簇的天花板"，
    // 场景是"当前场景要多狠"，两者取更严的那个（顺序无关，便于分簇调）。
    const int cluster_pct = (idx==prime_) ? p_.prime_pct
                          : (idx==little_) ? p_.little_pct : p_.mid_pct;
    if(cluster_pct>0 && eff>0) eff=std::min(eff,std::max(0,std::min(100,cluster_pct)));
    if(p_.big_offset!=0 && idx!=prime_) eff-=p_.big_offset;
    if(p_.top_shave>0 && (idx!=prime_ || !p_.top_shave_protect_prime)) eff-=p_.top_shave;
    // 负载动态收紧：高负载继续压，负载回落再放回去（不会超过场景/簇上限）
    if(p_.dyn && idx<static_cast<int>(dyn_off_.size()) && dyn_off_[idx]>0){
      eff-=dyn_off_[idx];
      // dyn_floor_pct 是"动态收紧的下限"，只在收紧生效时兜底；
      // 没被收紧过时不能拿它去压 big_offset / top_shave 算出来的值。
      const int fl=std::max(0,std::min(100,p_.dyn_floor_pct));
      if(eff<fl) eff=fl;
    }
    if(eff<20 && q>0) eff=20;
    if(eff>100) eff=100;
    if(!p_.enabled || !scope_ok) eff=100;
    long cap=p.hardware_max>0?p.hardware_max*eff/100:0;
    cap=snap(p,cap);
    caps_.push_back({p.name,cap,eff,p_.enabled&&scope_ok&&q<100,false});
  }
}
// 负载反馈：高负载继续收紧、低负载放松，单次数值受 dyn_step 限制，
// 节流 dyn_interval_ms（Scene 的 limiter 也是秒级刷新，没必要每轮都动）。
void SceneLimiter::update_load(const CpuUtilSampler& sampler, long now){
  if(!p_.enabled || !p_.dyn) return;
  if(policies_.empty()) return;
  if(dyn_ms_>=0 && now-dyn_ms_ < std::max(0,p_.dyn_interval_ms)) return;
  dyn_ms_=now;
  if(load_.size()!=policies_.size()) load_.assign(policies_.size(),-1);
  if(dyn_off_.size()!=policies_.size()) dyn_off_.assign(policies_.size(),0);
  const int limit=std::max(0,100-std::max(0,std::min(100,p_.dyn_floor_pct)));
  bool changed=false;
  for(size_t i=0;i<policies_.size();++i){
    const int load=sampler.policy_load(policies_[i]);
    load_[i]=load;
    if(load<0) continue;                       // 无数据：不动
    int& off=dyn_off_[i];
    if(load>=p_.dyn_high){
      const int nv=std::min(off+std::max(0,p_.dyn_step),limit);
      if(nv!=off){off=nv;changed=true;}
    }else if(load<=p_.dyn_low){
      const int nv=std::max(off-std::max(0,p_.dyn_step),0);
      if(nv!=off){off=nv;changed=true;}
    }
  }
  if(changed) recompute();
}
// 名单变化可能让当前场景失效：重新分类一次，避免名单清空后仍停在旧场景
void SceneLimiter::observe(const std::string& pkg,long now){SceneKind next=classify(pkg);if(next==SceneKind::kStatic){active_scene_=next;active_package_=pkg;pending_since_=-1;recompute();return;}if(next!=pending_||pkg!=pending_package_){pending_=next;pending_package_=pkg;pending_since_=now;if(p_.min_dwell_sec<=0){active_scene_=next;active_package_=pkg;recompute();}return;}if(active_scene_!=next&&pending_since_>=0&&now-pending_since_>=std::max(0,p_.min_dwell_sec)*1000){active_scene_=next;active_package_=pkg;recompute();}}
std::vector<SceneCap> SceneLimiter::caps()const{return caps_;}void SceneLimiter::reset(){active_scene_=pending_=SceneKind::kStatic;active_package_.clear();pending_package_.clear();pending_since_=-1;recompute();}
int SceneLimiter::active_pct()const{return pct(active_scene_);}
}
