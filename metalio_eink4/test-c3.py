from pathlib import Path
import subprocess
R=Path('c3/src')
s=(R/'sync/SyncOnSleep.cpp').read_text()
m=(R/'main.cpp').read_text()
r=(R/'activities/reader/EpubReaderActivity.cpp').read_text()
def fn(src,prefix):
 a=src.index(prefix);return src[a:src.index('\n}',a)+2]+'\n'
code='''
#include <cassert>
#include <vector>
#include <memory>
#include <optional>
#include <string>
#include <algorithm>
#include <cstdio>
enum class KOReaderServerType { KOSYNC, OTHER };
enum class KOReaderSyncBehavior { SMART, ASK };
enum class DocumentMatchMethod { BINARY, FILENAME };
struct Header{std::string name,value;};
struct Store{
 bool enabled=true, auth=true, meta=false, clips=false;
 std::string url="https://sync.ybx.app";
 KOReaderServerType type=KOReaderServerType::KOSYNC;
 KOReaderSyncBehavior behavior=KOReaderSyncBehavior::SMART;
 DocumentMatchMethod method=DocumentMatchMethod::BINARY;
 std::vector<Header> headers;
 bool getSyncOnSleep()const{return enabled;}bool hasCredentials()const{return auth;}
 auto getServerType()const{return type;}auto getSyncBehavior()const{return behavior;}
 auto getMatchMethod()const{return method;}bool getSendMetadata()const{return meta;}bool getSyncClippings()const{return clips;}
 auto getBaseUrl()const{return url;}bool isYbxServer()const{return url=="https://sync.ybx.app";}const auto& getCustomHeaders()const{return headers;}
} KOREADER_STORE;
struct KOReaderProgress{float percentage;std::string document;};
int requests=0,writes=0;
struct KOReaderSyncClient{
 enum Error{OK,NOT_FOUND,ERROR};
 static Error getProgress(std::string id, KOReaderProgress& p);
};
struct GfxRenderer{struct FrameBufferLoan{FrameBufferLoan(GfxRenderer&){} };} screen;
struct RenderLock{};
namespace trustedtime{bool valid=true,ready=false;bool trustedNow(){return valid;}bool syncNow(int){valid=ready;return false;}}bool returningToReader=false;namespace bleturner{bool busy=false;bool holdsHeap(){return busy;}}
enum JoinPurpose{OpenBook};enum{WIFI_MODE_NULL=0,WIFI_OFF=0};
struct Wifi{int state=0;int getMode(){return state;}void mode(int v){state=v;}void disconnect(bool){}} WiFi;
bool network=true;bool joinWifiForSleep(bool,JoinPurpose){WiFi.state=1;return network;}
#define LOG_INF(...)
#define LOG_ERR(...)
struct SleepBook{std::string path;KOReaderProgress progress;};
std::optional<SleepBook> sleepBook;
namespace syncEngine{
bool ybxAutoEnabled();void syncOnSleep();std::optional<float> ybxOnOpen(const std::string&,GfxRenderer&);
struct Pull{std::string documentHash="id";bool extensionsSynced=true;KOReaderSyncClient::Error result=KOReaderSyncClient::OK;KOReaderProgress remote={.48f};} server;
std::string documentId(std::string path){return path.empty()?"":"id";}
Pull pull(std::string,bool){return server;}
KOReaderSyncClient::Error push(KOReaderProgress p){assert(p.document=="id");++writes;return KOReaderSyncClient::OK;}
}
KOReaderSyncClient::Error KOReaderSyncClient::getProgress(std::string id,KOReaderProgress& p){
 assert(id=="id");requests++;p=syncEngine::server.remote;return syncEngine::server.result;
}
'''
code+=fn(s,'bool syncEngine::ybxAutoEnabled')+fn(s,'void syncEngine::syncOnSleep')+fn(m,'static bool haveYbxClock')+fn(m,'std::optional<float> syncEngine::ybxOnOpen')
code+=r[r.index('struct ProgressRange'):r.index('bool bookmarkMatchesProgress')].replace('std::shared_ptr<Epub>','std::shared_ptr<TestEpub>') if False else ''
code+='''
struct Epub{size_t getBookSize(){return 10000;}int getSpineItemsCount(){return 2;}
 int getSpineIndexForSize(size_t b){return b<=5000?0:1;}
 size_t getCumulativeSpineItemSize(int i){return 5000*(i+1);}
 float calculateProgress(int i,float f){return (i+f)/2;}
};
'''+r[r.index('struct ProgressRange'):r.index('bool bookmarkMatchesProgress')]+'''
struct EpubReaderActivity{
 std::shared_ptr<Epub> epub=std::make_shared<Epub>();
 int currentSpineIndex=0, nextPageNumber=40, cachedChapterTotalPageCount=101;
 std::optional<int> cachedVisibleTextOffset=10,section;
 bool pendingPercentJump=false;float pendingSpineProgress=0;
 void clearDeferredReposition(){cachedChapterTotalPageCount=0;cachedVisibleTextOffset.reset();}
 void setTargetSize(size_t);
 void apply(std::optional<float> remote,bool progressLoaded=true){
'''+r[r.index('  // A legacy cache'):r.index('  loadLinkStack();')]+'''
 }
};

int main(){
 using namespace syncEngine;
 auto read=[](){auto v=ybxOnOpen("book",screen);assert(!WiFi.state);return v;};
 assert(read()==.48f && requests==1 && writes==0);
 auto &k=KOREADER_STORE;
 k.url+=".other";assert(!read());k={};
 k.enabled=false;assert(!read());k={};k.auth=false;assert(!read());k={};
 k.meta=true;assert(!read());k={};k.clips=true;assert(!read());k={};
 k.headers.push_back({"extra","value"});assert(!read());k={};
 k.type=KOReaderServerType::OTHER;assert(!read());k={};
 k.method=DocumentMatchMethod::FILENAME;assert(!read());k={};
 k.behavior=KOReaderSyncBehavior::ASK;assert(!read());k={};
 bleturner::busy=true;assert(!read());bleturner::busy=false;
 returningToReader=true;assert(!read());trustedtime::valid=false;assert(!read());trustedtime::valid=true;network=false;assert(!read());network=true;
 assert(!ybxOnOpen("",screen));assert(requests==1);trustedtime::valid=false;trustedtime::ready=true;assert(read()==.48f);
 WiFi.state=2;assert(!ybxOnOpen("x",screen)&&WiFi.state==2);WiFi.state=0;
 server.remote.percentage=1.2;assert(!read());server.remote.percentage=-.01;assert(!read());
 server.remote.percentage=.48;
 auto sleep=[](float v){sleepBook=SleepBook{"book",{v}};syncOnSleep();assert(!sleepBook);};
 sleep(.12);sleep(.48);
 server.result=KOReaderSyncClient::ERROR;assert(!read());sleep(.80);
 server.result=KOReaderSyncClient::NOT_FOUND;assert(!read());sleep(.80);assert(!writes);
 server.result=KOReaderSyncClient::OK;sleep(.81);assert(writes==1);
 for (int n : {2,10,127}) {
   for (float f : {.6f,.91f,.936f,1.f}) {
     server.remote.percentage=f;
     int page=std::min(n-1,int(f*n));
     for(int reopen=0;reopen<2;++reopen) sleep(float(page)/float(n));
     assert(writes==1);
   }
 }
 for(int n : {2,10,127}) for(int page=1;page<n;page++){
    EpubReaderActivity b;b.nextPageNumber=page-1;b.cachedChapterTotalPageCount=n;
    b.apply(float(page)/n/2);assert(b.pendingPercentJump&&int(b.pendingSpineProgress*n)==page);
 }
 EpubReaderActivity boundary;boundary.apply(.50f);assert(boundary.currentSpineIndex==1);
 EpubReaderActivity a;a.apply(.1);a.apply(.2);assert(!a.pendingPercentJump&&a.cachedVisibleTextOffset);
 a.apply(.63);assert(a.pendingPercentJump&&a.currentSpineIndex==1&&a.pendingSpineProgress>.25&&a.pendingSpineProgress<.27&&!a.cachedVisibleTextOffset);
 a={};a.cachedChapterTotalPageCount=0;a.apply(.99);assert(!a.pendingPercentJump);a.apply(1.0f,false);assert(a.currentSpineIndex==1&&a.pendingSpineProgress<=1);
 puts("PASS C3 native: opt-in, credentials, exact profile/host, BLE, offline, radio ownership, binary ID, errors, ahead/behind/equal, unknown page count, fractional chapter and end.");
}
'''
Path('test-c3.cpp').write_text(code)
subprocess.run(['clang++','-std=c++20','-fsanitize=address,undefined','test-c3.cpp','-o','test-c3'],check=True)
subprocess.run(['./test-c3'],check=True)
