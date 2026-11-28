#include "smart_mode.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

using namespace powerd;

int main() {
  int fail = 0;
  auto check = [&](bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++fail; }
  };
  const std::string path = "/tmp/powerd-smart-learn-XXXXXX";
  char buf[128];
  std::snprintf(buf, sizeof(buf), "%s", path.c_str());
  int fd = ::mkstemp(buf);
  if (fd >= 0) ::close(fd);
  const std::string learn = buf;

  SmartParams p;
  p.enabled = true;
  p.learn = false;
  SmartController c;
  c.configure(p, learn);

  auto d = c.tick(5, 5, 40, true, true, false, 1000);
  check(d.state == SmartState::kGaming && d.changed, "known game enters GAMING immediately");
  check(d.gpu_pct == 100 && d.cpu_pct[3] == 100, "GAMING opens hardware ceilings");

  c.reset();
  d = c.tick(90, 10, 40, true, false, false, 2000);
  check(d.state == SmartState::kDeepIdle, "upward transition waits for confirmation");
  d = c.tick(90, 10, 40, true, false, false, 4000);
  check(d.state == SmartState::kHeavy && d.changed, "second heavy tick enters HEAVY");
  check(d.cpu_pct[3] == 90 && d.gpu_pct == 85, "HEAVY uses expected curve");

  c.reset();
  d = c.tick(10, 10, 80, true, false, false, 6000);
  d = c.tick(10, 10, 80, true, false, false, 8000);
  check(d.state == SmartState::kSustained, "temperature raises SUSTAINED");

  p.cpu_cap = {{50, 55, 60, 65}};
  p.gpu_cap = 70;
  c.configure(p, learn);
  d = c.tick(90, 90, 40, true, true, false, 10000);
  check(d.cpu_pct[3] <= 65 && d.gpu_pct <= 70, "SMART_PCT_* acts as global ceiling");

  p.learn = true;
  p.learn_rate = 6;
  p.alpha_min = -8;
  p.alpha_max = 8;
  c.configure(p, learn);
  c.tick(95, 95, 80, true, false, false, 20000);
  c.tick(95, 95, 80, true, false, false, 320000);
  check(c.alpha() > 0, "hot heavy session nudges alpha toward battery");
  {
    std::ifstream f(learn);
    int a = 0;
    check(static_cast<bool>(f >> a) && a > 0, "learned alpha persisted");
  }
  ::unlink(learn.c_str());
  std::printf("test_smart_mode: %s\n", fail ? "FAILED" : "OK");
  return fail ? 1 : 0;
}
