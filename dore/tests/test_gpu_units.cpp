// read_gpu_max_hz 单位换算 + cur==0 仍 apply
#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>
#include <sys/stat.h>
#include <cstdlib>

#include "gpu_control.hpp"
#include "logger.hpp"

using namespace powerd;

namespace {
int g_fail = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_fail;
  }
}

std::string tmp_path(const char* tag) {
  char buf[] = "/tmp/powerd-gpu-XXXXXX";
  int fd = ::mkstemp(buf);
  if (fd >= 0) ::close(fd);
  return std::string(buf) + tag;
}
}  // namespace

int main() {
  Logger::instance().set_level(LogLevel::kError);

  {
    const std::string path = tmp_path("-mhz");
    {
      std::ofstream f(path);
      f << "1000\n";
    }
    GpuDevice d;
    d.max_path = path;
    d.max_is_mhz = true;
    d.valid = true;
    check(read_gpu_max_hz(d) == 1000000000L, "MHz 1000 应换成 1e9 Hz");
    ::unlink(path.c_str());
  }

  {
    const std::string path = tmp_path("-hz");
    {
      std::ofstream f(path);
      f << "850000000\n";
    }
    GpuDevice d;
    d.max_path = path;
    d.max_is_mhz = false;
    d.valid = true;
    check(read_gpu_max_hz(d) == 850000000L, "Hz 节点应原样返回");
    ::unlink(path.c_str());
  }

  {
    GpuDevice d;
    d.max_path = "/tmp/powerd-gpu-missing-should-not-exist";
    d.max_is_mhz = true;
    check(read_gpu_max_hz(d) == 0, "缺失节点返回 0");
  }

  {
    GpuDevice d;
    d.valid = true;
    d.max_path = tmp_path("-apply");
    d.max_is_mhz = true;
    d.hardware_max = 1000000000L;
    {
      std::ofstream f(d.max_path);
      f << "0\n";
    }
    GpuCapExecutor exec(true, d);
    check(exec.apply(d.hardware_max, 0), "cur==0 必须 apply");
    check(exec.write_count() >= 1, "cur==0 apply 应计数写入");
    ::unlink(d.max_path.c_str());
  }

  {
    GpuDevice d;
    d.valid = true;
    d.max_path = tmp_path("-pwr-max");
    d.max_is_mhz = false;
    d.max_pwrlevel_path = tmp_path("-pwr-level");
    d.freqs = {1000000000L, 750000000L, 500000000L, 250000000L};
    d.hardware_max = 1000000000L;
    { std::ofstream f(d.max_path); f << "500000000\n"; }
    { std::ofstream f(d.max_pwrlevel_path); f << "0\n"; }
    GpuCapExecutor exec(false, d);
    check(exec.apply(500000000L, 500000000L), "频率相同时仍应纠正 pwrlevel");
    std::ifstream pf(d.max_pwrlevel_path);
    long level = -1;
    pf >> level;
    check(level == 2, "pwrlevel 应写到目标频点索引 2");
    ::unlink(d.max_path.c_str());
    ::unlink(d.max_pwrlevel_path.c_str());
  }

  {
    GpuDevice d;
    d.valid = true;
    d.max_path = tmp_path("-pwr-fail-max");
    d.max_is_mhz = false;
    d.max_pwrlevel_path = tmp_path("-pwr-fail-dir");
    d.freqs = {1000000000L, 750000000L, 500000000L, 250000000L};
    d.hardware_max = 1000000000L;
    { std::ofstream f(d.max_path); f << "500000000\n"; }
    ::mkdir(d.max_pwrlevel_path.c_str(), 0755);
    GpuCapExecutor exec(false, d);
    check(!exec.apply(500000000L, 500000000L), "pwrlevel 写失败不得报成功");
    check(exec.error_count() > 0, "pwrlevel 写失败应计错误");
    ::rmdir(d.max_pwrlevel_path.c_str());
    ::unlink(d.max_path.c_str());
  }

  if (g_fail == 0) std::printf("test_gpu_units: OK\n");
  else std::printf("test_gpu_units: %d FAILED\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
