#include <cassert>
#include <fstream>
#include <iostream>
#include "config.hpp"
#include "sampler.hpp"

int main() {
  using namespace powerd;
  std::string k, v;
  assert(parse_config_line(" AUX_UP = 80 # comment", &k, &v));
  assert(k == "AUX_UP" && v == "80");
  assert(!parse_config_line("AUX_UP", &k, &v));

  ConfigLoader c;
  c.load_defaults();
  assert(c.get_long("AUX_UP") == 70);
  assert(c.apply_override("AUX_UP=81"));
  assert(c.get_long("AUX_UP") == 81);
  assert(c.get_bool("AUX_ENABLED"));

  const char* p = "/tmp/powerd-test-stat";
  { std::ofstream f(p); f << "cpu0 10 0 10 80 0 0 0 0\ncpu1 20 0 20 60 0 0 0 0\n"; }
  CpuUtilSampler s;
  assert(s.sample(p));
  // 每个 CPU 的忙时增量 20 / 总增量 40 = 50%（聚合后仍是 50%）
  { std::ofstream f(p); f << "cpu0 40 0 0 100 0 0 0 0\ncpu1 80 0 0 100 0 0 0 0\n"; }
  assert(s.sample(p));
  CpuPolicy pol; pol.name = "policy0"; pol.cpus = {0, 1};
  assert(s.policy_load(pol) == 50);
  std::cout << "all core tests passed\n";
}
