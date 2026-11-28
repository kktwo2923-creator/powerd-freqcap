#include "game_state.hpp"
#include "mod_path.hpp"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "logger.hpp"
#include "fas_games.hpp"
namespace powerd {
namespace { std::string trim(std::string s){size_t b=0,e=s.size();while(b<e&&std::isspace((unsigned char)s[b]))++b;while(e>b&&std::isspace((unsigned char)s[e-1]))--e;return s.substr(b,e-b);} }
const char* game_state_name(GameState s){switch(s){case GameState::kNormal:return "normal";case GameState::kGameEnter:return "game_enter";case GameState::kGameFas:return "game_fas";case GameState::kGameSystem:return "game_system";default:return "game_exit_grace";}}
GameTakeover parse_game_takeover(const std::string&v){if(v=="system")return GameTakeover::kSystem;if(v=="fas")return GameTakeover::kFas;return GameTakeover::kAuto;}
bool DryRunFasBackend::start(const std::string&p){package_=p;running_=true;last_frame_ms_=-1;Logger::instance().info("FAS backend start (dry-run="+std::string(dry_run_?"true":"false")+") package="+p);return true;}
void DryRunFasBackend::stop(){running_=false;package_.clear();last_frame_ms_=-1;}
bool DryRunFasBackend::has_recent_frame(long now,long timeout)const{return running_&&last_frame_ms_>=0&&now>=last_frame_ms_&&now-last_frame_ms_<=timeout;}
FasProcessBackend::FasProcessBackend(std::string b,std::string r,bool d):bin_path_(std::move(b)),run_dir_(std::move(r)),dry_run_(d){}
FasProcessBackend::~FasProcessBackend(){stop();}
namespace {
bool mkdir_p(const std::string& path, mode_t mode = 0755) {
  if (path.empty()) return false;
  std::string cur;
  for (size_t i = 0; i <= path.size(); ++i) {
    if (i == path.size() || path[i] == '/') {
      if (!cur.empty() && cur != "/") {
        if (::mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) return false;
      }
    }
    if (i < path.size()) cur += path[i];
  }
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
}  // namespace

bool FasProcessBackend::start(const std::string&p){if(running())return true;package_=p;if(dry_run_){running_=true;Logger::instance().info("FAS(dry-run) start bin="+bin_path_+" package="+p);return true;}if(run_dir_.empty()||access(bin_path_.c_str(),X_OK)!=0){running_=false;return false;}if(!mkdir_p(run_dir_,0755))return false;std::ofstream(run_dir_+"/fas-games.toml")<<generate_fas_games_toml({package_});
pid_t child=fork();if(child<0)return false;if(child==0){setsid();int fd=open("/dev/null",O_RDWR);if(fd>=0){dup2(fd,0);dup2(fd,1);dup2(fd,2);if(fd>2)close(fd);}execl(bin_path_.c_str(),bin_path_.c_str(),"run",(run_dir_+"/fas-games.toml").c_str(),(char*)nullptr);_exit(127);}pid_=child;stamp_valid_=false;last_stamp_=-1;stamp_ms_=0;std::ofstream(run_dir_+"/fas.pid")<<pid_<<'\n';std::ofstream(run_dir_+"/fas.cmd")<<fas_run_command(run_dir_+"/fas-games.toml")<<'\n';return true;}
void FasProcessBackend::stop(){if(dry_run_){pid_=-1;running_=false;package_.clear();return;}if(pid_<=0)return;int st=0;kill(pid_,SIGTERM);for(int i=0;i<50;i++){pid_t r=waitpid(pid_,&st,WNOHANG);if(r==pid_|| (r<0&&errno==ECHILD)){pid_=-1;break;}usleep(20000);}if(pid_>0){kill(pid_,SIGKILL);waitpid(pid_,&st,0);pid_=-1;}unlink((run_dir_+"/fas.pid").c_str());package_.clear();}
void FasProcessBackend::reconfigure(const std::string&b,const std::string&r,bool d){stop();bin_path_=b;run_dir_=r;dry_run_=d;pid_=-1;running_=false;package_.clear();stamp_valid_=false;last_stamp_=-1;stamp_ms_=0;}
bool FasProcessBackend::running()const{if(dry_run_)return running_;if(pid_<=0)return false;int st=0;pid_t r=waitpid(pid_,&st,WNOHANG);if(r==pid_||(r<0&&errno==ECHILD)){pid_=-1;running_=false;return false;}return kill(pid_,0)==0;}
bool FasProcessBackend::has_recent_frame(long now,long timeout)const{
  if(!running()||now<0)return false;
  if(dry_run_)return false;
  std::ifstream f(run_dir_+"/last_frame_ms");
  long ts=-1;
  if(!(f>>ts)||ts<0){
    // 有的 fas-rs 只写 fps、不写 last_frame_ms：退化成看 fps 文件是否还在更新。
    // 直接判「无帧」会让游戏在 10s 后被踢回系统接管（FAS 整条失效）。
    struct stat st{};
    if(::stat((run_dir_+"/fps").c_str(),&st)==0){
      const long wall=static_cast<long>(::time(nullptr));
      return wall-static_cast<long>(st.st_mtime)<=timeout/1000+1;
    }
    return false;
  }
  if(!stamp_valid_||ts!=last_stamp_){
    // 帧戳变了 = 有新帧；用**本地**时钟记变化时刻，不跟 fas-rs 的时钟源做减法
    last_stamp_=ts; stamp_ms_=now; stamp_valid_=true;
    return true;
  }
  return now-stamp_ms_<=timeout;
}
std::vector<std::string> parse_games_csv(const std::string&v){std::vector<std::string>o;std::stringstream s(v);std::string x;while(std::getline(s,x,',')){x=trim(x);if(!x.empty())o.push_back(x);}return o;}
std::vector<std::string> read_games_file(const std::string&p){std::vector<std::string>o;std::ifstream f(p);std::string x;while(std::getline(f,x)){x=trim(x);if(!x.empty()&&x[0]!='#')o.push_back(x);}return o;}
GameStateMachine::GameStateMachine(GameTakeover t,long g,long n,FasBackend*b):takeover_(t),exit_grace_ms_(std::max(0L,g)),no_frame_timeout_ms_(std::max(0L,n)),backend_(b){}
void GameStateMachine::set_games(const std::vector<std::string>&g){games_.clear();for(const auto&x:g){const auto n=strip_pkg_process_suffix(x);if(!n.empty())games_.insert(n);}} bool GameStateMachine::is_game_package(const std::string&p)const{return games_.count(strip_pkg_process_suffix(p))>0;}
void GameStateMachine::update(const std::string&fg,bool fengchi,long now){const std::string fg_n=strip_pkg_process_suffix(fg);bool game=is_game_package(fg_n);if(state_==GameState::kNormal&&game){package_=fg_n;state_=GameState::kGameEnter;}else if(state_==GameState::kGameEnter){bool fas=takeover_==GameTakeover::kFas||(takeover_==GameTakeover::kAuto&&!fengchi);if(fas&&backend_&&backend_->start(package_))state_=GameState::kGameFas;else state_=GameState::kGameSystem;}else if(state_==GameState::kGameFas){if(!game){if(backend_)backend_->stop();state_=GameState::kGameExitGrace;grace_deadline_ms_=now+exit_grace_ms_;}else if(!backend_||!backend_->running()||!backend_->has_recent_frame(now,no_frame_timeout_ms_)){if(backend_)backend_->stop();state_=GameState::kGameSystem;}}else if(state_==GameState::kGameSystem&&!game){state_=GameState::kGameExitGrace;grace_deadline_ms_=now+exit_grace_ms_;}else if(state_==GameState::kGameExitGrace){if(game){package_=fg_n;state_=GameState::kGameEnter;}else if(now>=grace_deadline_ms_){state_=GameState::kNormal;package_.clear();grace_deadline_ms_=-1;}}}
}
