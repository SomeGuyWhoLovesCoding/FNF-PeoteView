#include "../src/underlying/data/chart/fvc6/fvc6.h"
#include <cstdio>
#include <fstream>
#include <vector>
int main(){
  const char* path="bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc";
  std::ifstream in(path,std::ios::binary|std::ios::ate);
  if(!in){std::printf("no file\n");return 1;}
  size_t n=(size_t)in.tellg(); in.seekg(0);
  std::vector<uint8_t> b(n); in.read((char*)b.data(),n);
  fvc6::ParsedFile pf;
  bool ok=fvc6::parseFile(b.data(),b.size(),pf);
  std::printf("parse=%d ver=%u shards=%u notes=%llu seeks=%zu base=%lld\n",(int)ok,pf.hdr.ver,pf.hdr.shardCount,(unsigned long long)pf.hdr.noteCount,pf.seekOffsets.size(),(long long)pf.seekBaseSecond);
  if(ok && pf.hdr.shardCount>0){
    std::printf("dir0 base=%.17g span=%u notes=%llu bytes=%llu flags=0x%x\n",pf.dir[0].basePos(),pf.dir[0].spanUnits,(unsigned long long)pf.dir[0].noteCount,(unsigned long long)pf.dir[0].compressedBytes,pf.dir[0].flags);
    std::vector<fvc6::Note> out;
    bool dok=fvc6::decodeFileShard(b.data()+pf.offsets[0],(size_t)pf.dir[0].compressedBytes,pf.dir[0],out);
    std::printf("decode0=%d count=%zu first=%.17g last=%.17g\n",(int)dok,out.size(),out.empty()?0.0:out.front().pos,out.empty()?0.0:out.back().pos);
  }
  return ok?0:1;
}
