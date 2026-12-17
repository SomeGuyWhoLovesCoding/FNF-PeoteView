#include "fvc6/fvc6.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>
using namespace fvc6;

static std::vector<Note> makeChart(size_t n, double step, int variant) {
    std::vector<Note> notes; notes.reserve(n);
    for (size_t i=0;i<n;++i) {
        double pos=(double)i*step;
        uint32_t idx=(uint32_t)(i%4), lane=(uint32_t)((i/4)%2), type=lane;
        double dur=(i%8==0)?step*3.0:0.0;
        if (variant==1) {
            idx=(uint32_t)(i%4); lane=(uint32_t)((i/4)%2); type=0; dur=0.0;
        } else if (variant==2) {
            pos=(double)i*step + ((i%7==0)?0.003:0.0);
            dur=(i%11==0)?0.25:0.0;
        }
        if (variant == 3) {
            // heterogeneous sections: rhythm and fields switch every 2 s
            int sec = (int)(pos / 2.0);
            static const double steps[4] = {0.04, 0.06, 0.08, 0.10};
            (void)sec;
            double local = fmod(pos, 2.0);
            pos = floor(pos / 2.0) * 2.0 + floor(local / steps[(i/97)%4]) * steps[(i/97)%4];
            idx = (uint32_t)((i + sec * 3) % 4);
            lane = (uint32_t)((i / 2 + sec) % 2);
            type = (uint32_t)(sec % 5);
            dur = (i % 13 == 0) ? 0.125 * (1 + sec % 3) : 0.0;
            if (i > 0) {
                while (pos < notes.back().pos) pos += 0.001;
            }
        }
        notes.push_back(makeNote(pos,dur,idx,type,lane));
    }
    return notes;
}
int main(int argc,char**argv){
    double D=atof(argv[1]);
    size_t n=(size_t)atoll(argv[2]);
    double step=atof(argv[3]);
    int variant=atoi(argv[4]);
    
    auto notes=makeChart(n,step,variant);
    std::vector<uint8_t> bytes;
    if(!encodeFile(notes.data(),notes.size(),bytes,1)){printf("FAIL\n");return 1;}
    size_t sc = fvc6::planShards(notes.data(), notes.size()).size();
    printf("D=%.3f n=%zu step=%.4f var=%d bytes=%zu B/note=%.4f shards=%zu\n",D,n,step,variant,bytes.size(),(double)bytes.size()/(double)n,sc);
    return 0;
}
