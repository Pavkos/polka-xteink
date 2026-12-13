#pragma once
#include <array>
#include <cstdint>

namespace polka {
struct PeriodTotals {
  uint32_t week = 0, previous = 0, total = 0, best = 0, active = 0, average = 0;
};

// 31 chronological entries, ending on the snapshot date, including missing days as zero.
inline PeriodTotals periods(const std::array<uint32_t,31>& days) {
  PeriodTotals out;
  uint32_t qualified = 0;
  for (int age=0; age<30; ++age) {
    const uint32_t t = days[30-age];
    if (age < 7) out.week += t;
    else if (age < 14) out.previous += t;
    out.total += t;
    if (t > out.best) out.best = t;
    if (t >= 60) { ++out.active; qualified += t; }
  }
  if (out.active) out.average = qualified / out.active;
  return out;
}
}
