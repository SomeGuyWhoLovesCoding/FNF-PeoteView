#include "../src/underlying/data/chart/fvc6/fvc6.h"
#include <cstdio>
#include <vector>
using namespace fvc6;
int main(){
  std::vector<Note> notes;
  for(size_t i=0;i<12000;i++){
    double step=0.075;
    double pos=(double)i*step;
    uint32_t idx=(uint32_t)(i%4), lane=(uint32_t)((i/4)%2), type=lane;
    double dur=(i%8==0)?step*3.0:0.0;
    notes.push_back(makeNote(pos,dur,idx,type,lane));
  }
  std::vector<uint8_t> one;
  bool ok=encodeFile(notes.data(),notes.size(),one,1);
  std::printf("ok=%d size=%zu hash=0x%016llx\n",(int)ok,one.size(),(unsigned long long)fnv1a(one.data(),one.size()));
  return 0;
}
