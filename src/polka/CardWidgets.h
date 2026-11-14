#pragma once
#include "Polka.h"
#include "system/Fonts.h"
#include "system/LanguageManager.h"
#include <GfxRenderer.h>
#include <algorithm>
#include <string>

namespace polka {
enum class CardMetric { Week, Streak, Calendar };
inline uint64_t widgetRevision(const Reading& r) { return (uint64_t(r.time)<<1) | r.ok; }
inline std::string duration(uint32_t seconds,bool ru) {
  return std::to_string(seconds/60)+(ru?" мин":" min")+
         (seconds%60 ? " "+std::to_string(seconds%60)+(ru?" с":" s") : "");
}
// A snapshot contains 31 days, never a fabricated year of empty days.
inline uint64_t drawCardWidget(GfxRenderer& g,int x,int y,int w,int h,CardMetric metric) {
  const Reading r=reading(); const bool ru=LanguageManager::isRussian();
  g.rectangle.fill(x,y,w,h,false);
  const int left=x+12, right=x+w-12, top=y+6, small=systemFontIdForPointSize(8), normal=systemFontIdForPointSize(12);
  auto line=[&](int font,int yy,const std::string& value,bool bold) {
    if (yy+g.text.getLineHeight(font)>y+h || right<=left) return;
    const auto clipped=g.text.truncate(font,value.c_str(),right-left);
    g.text.renderUntranslated(font,left,yy,clipped.c_str(),true,bold?EpdFontFamily::BOLD:EpdFontFamily::REGULAR);
  };
  const char* name=metric==CardMetric::Week?(ru?"За неделю":"This week"):
      metric==CardMetric::Streak?(ru?"Серия чтения":"Reading streak"):(ru?"За 31 день":"Last 31 days");
  line(small,top,std::string(name)+(ru?" · билет":" · card"),false);
  const int yy=top+g.text.getLineHeight(small)+4;
  if (!r.ok) { line(small,yy,ru?"Нужна синхронизация":"Sync to see totals",false); return widgetRevision(r); }
  const int64_t day=(int64_t(r.time)+r.timezoneMinutes*60)/86400;
  const int weekday=int((day+3)%7);
  uint32_t sum=0; for (const auto value:r.days) sum+=value;
  line(normal,yy,metric==CardMetric::Streak?std::to_string(r.streak)+(ru?" дн.":" days"):
       duration(metric==CardMetric::Week?r.week:sum,ru),true);
  const int n=metric==CardMetric::Calendar?31:7;
  const int start=metric==CardMetric::Calendar?0:30-weekday;
  const int plotTop=yy+g.text.getLineHeight(normal)+6, floor=std::min(y+h-8,plotTop+110);
  if (floor-plotTop>=8 && right-left>=2*n) {
    uint32_t peak=1;
    for(int i=0;i<n && start+i<31;++i) peak=std::max(peak,r.days[start+i]);
    for(int i=0;i<n;++i) {
      const int bx=left+(right-left)*i/n, bw=std::max(1,(right-left)*(i+1)/n+left-bx-2);
      if (start+i>=31) continue;
      const uint32_t seconds=r.days[start+i];
      const int bh=metric==CardMetric::Streak?(seconds>=60?floor-plotTop:1):
          std::max<int>(1,int(uint64_t(seconds)*(floor-plotTop)/peak));
      g.rectangle.fill(bx,floor-bh,bw,bh,true);
    }
  }
  return widgetRevision(r);
}
}
