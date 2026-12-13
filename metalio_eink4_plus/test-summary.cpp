#include "src/sync/PolkaSummary.h"
#include <cassert>
#include <cstdio>
int main() {
 using namespace polka;
 Summary s{};
 constexpr int64_t today = 20400;
 constexpr auto now = today*DAY;
 assert(!s.active() && !s.streak() && !s.best() && !s.average());
 s.add(today,now-60-18000,100,300);
 assert(s.seconds[1]==60 && s.seconds[0]==40 && s.streak()==1 && s.active()==1);
 s.add(today,now+100,20,0);
 s.add(today,now-2*DAY,120,0);
 s.add(today,now-7*DAY,240,0);
 s.add(today,now-13*DAY,120,0);
 s.add(today,now-14*DAY,180,0);
 s.add(today,now-29*DAY,480,0);
 s.add(today,now-30*DAY,300,0);
 s.add(today,now+DAY,10,0);
 s.add(today,now,1,0);
 s.add(today,now,7*DAY+1,0);
 s.add(today,now,120,-800);
 assert(s.sessions==7 && s.streak()==3 && s.total(0,7)==240 && s.total(7,14)==360);
 assert(s.active()==7 && s.best()==480 && s.total(0,30)==1260 && s.average()==180);
 for(unsigned i=0;i<25;++i){char id[33];snprintf(id,sizeof id,"%032x",i);s.remember(id,"Книга",i,8000);}
 assert(s.count==10 && s.books[0].offset==24 && s.books[9].offset==15);
 assert(s.books[0].matches(Filter::Almost) && s.books[0].matches(Filter::Reading));
 s.remember("00000000000000000000000000000010","Конец",100,9900);
 assert(s.books[0].offset==100 && s.books[9].offset==15 && s.books[0].matches(Filter::Finished) && !s.books[0].matches(Filter::Almost));
 s.remember("00000000000000000000000000000010","Сначала",101,500);
 assert(!s.books[0].matches(Filter::Finished) && s.books[0].progress==500);
 puts("PASS Polka C3 history: midnight and timezone, windows, active days, streak, average, invalid input, filters, reread, eviction");
}
