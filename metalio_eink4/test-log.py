from pathlib import Path
import subprocess
s=Path('c3/src/sync/ReadingSessionLog.cpp').read_text()
code=r'''
#include "src/sync/PolkaSummary.h"
#include <cassert>
#include <memory>
#include <cstring>
#include <ArduinoJson.h>
#include <cstdio>
#include <ctime>
using std::string;
static string data;
static int seeks=0, reads=0;
static int64_t mockNow=1777000000;
namespace readingSessionLog { int64_t clockNow(){return mockNow;} }
namespace FsHelpers {
 bool hasReflowableBookExtension(const string& p){ return p.ends_with(".epub"); }
 bool hasXtcExtension(const string& p){return p.ends_with(".xtc");}
}
struct HalFile {
 size_t pos=0;
 size_t size(){return data.size();}
 operator bool()const{return true;}
 bool seek(size_t at){++seeks; pos=at;return pos<=data.size();}
 int read(char* b,size_t n){++reads; n=std::min(n,data.size()-pos);memcpy(b,data.data()+pos,n);pos+=n;return n;}
};
struct Store{
 bool exists(const char* p){return strcmp(p,"/gone.epub")!=0;}
 HalFile open(const char*){return {};}
} Storage;
struct SyncRequest{
 static bool parse(JsonDocument& d,char* t,size_t n){return !deserializeJson(d,t,n,DeserializationOption::NestingLimit(4));}
};
template<class T> auto makeUniqueNoThrow(size_t n){return std::make_unique<T>(n);}
'''
code+=s[s.index('constexpr char LOG_PATH'):s.index('// Unique per device:')]
code+=s[s.index('namespace {\nbool addLocalRecord'):]
code+=r'''
string record(string path, char ch='1', int start=1776999000, unsigned duration=80) {
 return "{\"doc\":\""+string(32,ch)+"\",\"secs\":"+std::to_string(duration)+",\"tz\":0,\"start\":"+std::to_string(start)+",\"to\":8800,\"title\":\"Книга\",\"path\":\""+path+"\"}\n";
}
int main(){
 setenv("TZ","UTC0",1);tzset();
 using namespace polka;
 auto loadNow=[](){Summary s{};reads=seeks=0;assert(load(s));return s;};
 data=record("/A/book.epub")+record("/B/book.epub")+record("/A/book.epub",'2');
 auto s=loadNow();
 assert(s.sessions==3 && s.count==2 && s.total(0,7)==240 && !s.partial);
 string path;
 assert(pathFor(s.books[0],path) && path=="/A/book.epub");
 assert(pathFor(s.books[1],path) && path=="/B/book.epub");
 data=record("/C/book.epub");
 assert(!pathFor(s.books[1],path));
 data=record("/where/../foreign.epub")+record("/gone.epub")+record("/bad.png");
 s=loadNow();for(int i=0;i<s.count;i++)assert(!pathFor(s.books[i],path));
 data=record("/future.epub",'3',1776999999,450);
 s=loadNow(); assert(s.partial&&!s.count&&!s.sessions);
 data=string(300000,'\n')+record("/ok.epub")+"{";
 s=loadNow(); assert(s.partial&&s.count==1&&s.sessions==1&&seeks==1&&reads<=257);
 assert(pathFor(s.books[0],path)&&path=="/ok.epub");
 data=string(300000,'x')+"\n"+record("/ok.epub");s=loadNow();
 assert(s.partial&&s.sessions==1&&reads<=257&&seeks==1);
 data=record("/ok.epub");data=string(128*1024-data.size(),' ')+data;
 data.insert(0,"abc\n");data.insert(4,record("/first.epub"));data.resize(4+128*1024);s=loadNow();
 assert(s.partial&&s.count==1&&pathFor(s.books[0],path)&&path=="/first.epub");
 mockNow=0;data=record("/ok.epub");s=loadNow();assert(s.noClock && !s.sessions && s.count==1);
 puts("PASS C3 ArduinoJson+fake SD: same names, sync ID change, seek bounds, cut files, malformed records, 300k blank lines, future, no clock, path check");
}
'''
Path('test-log.cpp').write_text(code)
subprocess.run(['clang++','-std=c++20','-fsanitize=address,undefined','-Ic3','-Ic3/.pio/libdeps/metalio_eink4-gh_release/ArduinoJson/src','test-log.cpp','-o','test-log'],check=True)
subprocess.run(['./test-log'],check=True)
