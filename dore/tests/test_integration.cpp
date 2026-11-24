#include <cstdio>
#include <vector>
#include "game_state.hpp"
#include "planner.hpp"
#include "scene_limiter.hpp"
using namespace powerd;
static int fails=0; static void ok(bool x,const char* m){if(!x){std::printf("FAIL: %s\n",m);++fails;}}
int main(){
  DryRunFasBackend b(true); GameStateMachine gsm(GameTakeover::kAuto,1000,10000,&b);
  gsm.set_games({"com.game"});
  CpuPolicy p; p.name="policy0"; p.hardware_max=2000; p.current_max=2000; p.freqs={2000,1500,1000};
  SceneLimiter sl; SceneLimiterParams sp; sp.min_dwell_sec=0; sp.music_pct=50; sl.configure(sp); sl.init_policies({p});
  long t=0; gsm.update("com.launcher",false,t); ok(gsm.state()==GameState::kNormal,"normal");
  sl.observe("com.music.player",t); ok(sl.active(),"scene active");
  auto cap=sl.caps()[0].cap; auto n=make_policy_plan("policy0",2000,1800,1600,cap,gsm.state());
  ok(n.mode==PolicyMode::kScene && n.final_max==cap,"scene plan");
  gsm.update("com.game",false,100); gsm.update("com.game",false,100); ok(gsm.state()==GameState::kGameFas,"game_fas");
  auto f=make_policy_plan("policy0",2000,0,1500,cap,gsm.state()); ok(f.mode==PolicyMode::kGameFas&&f.final_max==1500,"fas plan ignores scene");
  gsm.update("com.game",false,12000); ok(gsm.state()==GameState::kGameSystem,"game_system");
  auto s=make_policy_plan("policy0",2000,0,1500,cap,gsm.state()); ok(s.mode==PolicyMode::kGameSystem&&s.final_max==2000,"system plan restores hw");
  gsm.update("com.launcher",false,13000); gsm.update("com.launcher",false,14001); ok(gsm.state()==GameState::kNormal,"final normal");
  auto r=make_policy_plan("policy0",2000,1800,1600,0,gsm.state()); ok(r.mode==PolicyMode::kNormal&&r.final_max==1800,"final normal plan");
  std::printf(fails?"integration_tests: %d FAILED\n":"integration_tests: OK\n",fails); return fails?1:0;
}
