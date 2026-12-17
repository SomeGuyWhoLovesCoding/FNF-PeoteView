#include "../src/underlying/data/chart/fvc6/fvc6.h"
#include <cstdio>
#include <vector>
int main(){
  std::vector<fvc6::Note> notes;
  for(int i=0;i<64;++i) notes.push_back(fvc6::makeNote((double)i*0.01,0.0,3,1,0));
  auto spans=fvc6::planShards(notes.data(),notes.size());
  std::printf("spans=%zu\n",spans.size());
  std::vector<uint64_t> gd;
  for(size_t s=0;s<spans.size();++s){
    const auto& sp=spans[s];
    std::vector<uint8_t> blob; fvc6::FileShardMeta meta;
    double end=sp.basePos+sp.spanUnits*fvc6::kShardUnitSeconds;
    bool ok=fvc6::encodeFileShard(notes.data()+sp.begin,sp.count,sp.basePos,nullptr,0,blob,meta,end,sp.spanUnits);
    std::printf("s=%zu begin=%zu cnt=%zu base=%.17g units=%u end=%.17g ok=%d pos=%zu\n",s,sp.begin,sp.count,sp.basePos,sp.spanUnits,end,(int)ok,blob.size());
    if(!ok){ std::printf("first=%.17g last=%.17g\n",notes[sp.begin].pos,notes[sp.begin+sp.count-1].pos); }
  }
  std::vector<uint8_t> bytes; bool ok=fvc6::encodeFile(notes.data(),notes.size(),bytes);
  std::printf("encodeFile=%d bytes=%zu\n",(int)ok,bytes.size());
  return 0;
}
