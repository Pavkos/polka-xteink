#include "OtaUpdater.cpp"
Bytes readAll(string path){ifstream in(path,ios::binary);assert(in.good());return Bytes(istreambuf_iterator<char>(in),{});}
int main(int argc,char**argv){
 assert(argc==4); fault=argv[1];manifest=readAll(argv[2]);image=readAll(argv[3]);
 if(fault=="small")slot.size=2048;
 OtaUpdater u;
 assert(u.installUpdate()==OtaUpdater::UPDATE_OLDER_ERROR);
 auto result=u.checkForUpdate();
 if(fault=="same"||fault=="older")assert(result==OtaUpdater::NO_UPDATE);
 if(fault=="invalid"||fault=="redirect"||fault=="timeout"||fault=="slot"||fault=="small")assert(result!=OtaUpdater::OK);
 if(result==OtaUpdater::OK){
  assert(u.isUpdateNewer());
  if(fault=="stale"){manifest[72]^=1;assert(u.checkForUpdate()!=OtaUpdater::OK);assert(!u.isUpdateNewer());}
  assert((u.installUpdate()==OtaUpdater::OK)==(fault=="valid"));
 }else assert(!u.isUpdateNewer() && u.installUpdate()==OtaUpdater::UPDATE_OLDER_ERROR && written.empty());
 assert(!started && switched==(fault=="valid"));
 if(fault=="write"||fault=="drop"||fault=="bad"||fault=="unknown")assert(aborted);
 if(fault=="valid")assert(written==image && u.getProcessedSize()==image.size());
}
