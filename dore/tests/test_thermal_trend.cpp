// ThermalTrend 单测：稳定 / 升温 / 降温 / 限幅 / 关闭 / 复位
#include "thermal_trend.hpp"

#include <cstdio>

namespace {

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
      return 1;                                                              \
    }                                                                        \
  } while (0)

}  // namespace

int main() {
  // 1) 稳定温度：预测值 == 实测值
  {
    powerd::ThermalTrend t;
    t.configure(15, 8.0);
    CHECK(t.update(60, 0) == 60);       // 第一个样本只做基准
    CHECK(t.update(60, 2000) == 60);
    CHECK(t.update(60, 4000) == 60);
  }

  // 2) 升温：预测值高于实测，且不超过 max_rise
  {
    powerd::ThermalTrend t;
    t.configure(15, 8.0);
    CHECK(t.update(60, 0) == 60);
    const int p1 = t.update(61, 2000);   // 0.5 ℃/s
    CHECK(p1 > 61);
    const int p2 = t.update(62, 4000);
    CHECK(p2 > 62);
    CHECK(p2 <= 62 + 8);                 // 受 THERMAL_PREDICT_MAX_C 限制
  }

  // 3) 降温：不能"反向预测"出比实测更低的温度（否则会延迟降档后的恢复）
  {
    powerd::ThermalTrend t;
    t.configure(15, 8.0);
    t.update(80, 0);
    t.update(78, 2000);
    const int p = t.update(70, 4000);
    CHECK(p == 70);
  }

  // 4) 瞬时毛刺：40 -> 60（2 s）斜率被限到 2 ℃/s，预测最多 +max_rise
  {
    powerd::ThermalTrend t;
    t.configure(15, 8.0);
    t.update(40, 0);
    const int p = t.update(60, 2000);
    CHECK(p <= 60 + 8);
    CHECK(p > 55);
  }

  // 5) 关闭（horizon=0）：原样返回实测温度
  {
    powerd::ThermalTrend t;
    t.configure(0, 8.0);
    CHECK(!t.enabled());
    t.update(60, 0);
    CHECK(t.update(70, 2000) == 70);
  }

  // 6) 温度不可读（0）：复位，恢复后重新建基准
  {
    powerd::ThermalTrend t;
    t.configure(15, 8.0);
    t.update(60, 0);
    t.update(62, 2000);
    CHECK(t.update(0, 4000) == 0);
    CHECK(t.update(70, 6000) == 70);     // 复位后首个样本不带旧斜率
  }

  // 7) 采样过密（<500 ms）：沿用旧斜率，不把 1℃ 抖动放大成 2 ℃/s
  {
    powerd::ThermalTrend t;
    t.configure(4, 8.0);
    t.update(60, 0);
    t.update(61, 2000);                  // slope=0.5
    const int p = t.update(63, 2100);    // dt=100ms，应沿用 0.5 的斜率
    CHECK(p == 63 + 2);                  // 0.5*4 = 2
  }

  // 8) 负载/充电偏置：稳定温度下，100% 负载 + 充电 = +3℃（默认偏置 2/1）
  {
    powerd::ThermalTrend t;
    t.configure(15, 8.0, 2.0, 1.0);
    CHECK(t.update(60, 100, true, 0) == 60);        // 首个样本建基准
    CHECK(t.update(60, 100, true, 2000) == 63);     // 2 + 1
    CHECK(t.update(60, 0, false, 4000) == 60);      // 无负载不充电 -> 无偏置
    CHECK(t.update(60, 100, false, 6000) == 62);    // 只有负载偏置
  }

  // 9) 偏置也受 max_rise 总上限约束
  {
    powerd::ThermalTrend t;
    t.configure(15, 3.0, 5.0, 5.0);
    t.update(60, 100, true, 0);
    const int p = t.update(60, 100, true, 2000);
    CHECK(p == 60 + 3);
  }

  std::printf("thermal trend tests passed\n");
  return 0;
}
