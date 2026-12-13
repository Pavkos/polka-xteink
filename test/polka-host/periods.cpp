#include "../../src/polka/Periods.h"
#include <cassert>
#include <cstdio>
int main(){
  std::array<uint32_t,31> data{};
  data[30]=60; data[29]=60; data[28]=120; data[23]=240; data[17]=120;
  data[16]=180; data[1]=480; data[0]=100000;
  auto p=polka::periods(data);
  assert(p.week==240 && p.previous==360 && p.total==1260 && p.average==180 && p.active==7 && p.best==480);
  data.fill(0); data[30]=59; p=polka::periods(data);
  assert(p.week==59 && p.active==0 && p.average==0);
  puts("PASS X4 Pro periods and missing days");
}
