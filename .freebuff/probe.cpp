#include "../src/underlying/data/chart/fvc6/fvc6.h"
#include <cstdio>
#include <vector>
int main(){
  std::vector<fvc6::Note> notes;
  size_t n=12000; double step=0.075;
  for(size_t i=0;i<n;++i){
    double pos=(double)i*step + ((i%7==0)?0.003:0.0);
    double dur=(i%11==0)?0.25:0.0;
    notes.push_back(fvc6::makeNote(pos,dur,(uint32_t)(i%4),(uint32_t)((i/4)%2),(uint32_t)((i/4)%2)));
  }
  size_t i=6827; double base=512.0; double unit=fvc6::kShardUnitSeconds;
  double end4=base+(double)(fvc6::kShardUnitsLongMax+1)*unit;
  size_t lim=fvc6::lowerBoundPos(notes.data(),notes.size(),i,end4);
  std::vector<int64_t> rows;
  for(size_t k=i;k<lim;){ int64_t t=0; if(!fvc6::tickOfPos(notes[k].pos,t)){std::printf("tickfail\n");return 0;} if(rows.empty()||rows.back()!=t) rows.push_back(t); size_t k0=k++; while(k<lim && fvc6::bitsOf(notes[k].pos)==fvc6::bitsOf(notes[k0].pos)) ++k; }
  std::vector<int64_t> gaps(rows.size()-1); for(size_t k=1;k<rows.size();++k) gaps[k-1]=rows[k]-rows[k-1];
  std::printf("lim=%zu rows=%zu gaps=%zu\n",lim,rows.size(),gaps.size());
  for(size_t q=0;q<20 && q<gaps.size();++q) std::printf("g%zu=%lld\n",q,(long long)gaps[q]);
  { size_t lag=7,k=lag,matches=0,total=0,lastEnd=lag; while(k<gaps.size()){ ++total; int64_t ref=gaps[k-lag],cur=gaps[k]; if(cur==ref){++matches;lastEnd=k+1;} else { int64_t diff=cur>ref?cur-ref:ref-cur; int64_t tol=ref/1000>2?ref/1000:2; std::printf("lag7 mismatch k=%zu ref=%lld cur=%lld diff=%lld tol=%lld matches=%zu total=%zu\n",k,(long long)ref,(long long)cur,(long long)diff,(long long)tol,matches,total); if(diff>tol||matches*5<total*4) break; } ++k; } std::printf("lag7 end matches=%zu total=%zu lastEnd=%zu\n",matches,total,lastEnd); }
  size_t maxLag=std::min<size_t>(gaps.size()/2,128);
  for(size_t lag=1;lag<=maxLag;++lag){
    size_t k=lag,matches=0,total=0,lastEnd=lag;
    while(k<gaps.size()){
      ++total; int64_t ref=gaps[k-lag],cur=gaps[k];
      if(cur==ref){++matches;lastEnd=k+1;}
      else { int64_t diff=cur>ref?cur-ref:ref-cur; int64_t tol=ref/1000>2?ref/1000:2; if(diff>tol||matches*5<total*4) break; }
      ++k;
    }
    if(matches>=3 && lastEnd>=lag+2){
      int64_t span=rows[lastEnd]-rows[0]; double sec=(double)span*1e-13; int units=(int)std::ceil(sec/unit); if(units<8)units=8; if(units>32)units=32;
      std::printf("lag=%zu matches=%zu total=%zu lastEnd=%zu span=%.6f units=%d\n",lag,matches,total,lastEnd,sec,units);
    }
  }
  return 0;
}
