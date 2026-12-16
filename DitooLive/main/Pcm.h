#pragma once
#include <algorithm>
#include <cstdint>

namespace pcm {
// Symmetric 61-tap Blackman-windowed sinc, fc=3600 Hz at 24 kHz. Q15 taps
// sum to 32768. The 1.25 ms group delay applies separately in each direction.
// The maximum absolute sum (54292) fits a signed 32-bit accumulator at full scale.
constexpr int16_t fir[]={
  0,0,1,1,-4,-11,-10,8,35,41,0,-72,-111,-46,111,236,173,-112,-421,-437,
  0,646,925,368,-868,-1863,-1426,1032,4872,8401,9830,8401,4872,1032,-1426,
  -1863,-868,368,925,646,0,-437,-421,-112,173,236,111,-46,-111,-72,0,41,
  35,8,-10,-11,-4,1,1,0,0
};
inline int16_t scale(int v){return int16_t(std::clamp((v+16384)>>15,-32768,32767));}
inline int16_t decode(uint8_t code){
  unsigned x=uint8_t(~code);
  int m=(((x&15)*8+132)<<((x>>4)&7))-132;
  return (x&128)?-m:m;
}
inline uint8_t encode(int sample){
  unsigned x=std::min(32635,sample<0?-sample:sample)+132;
  unsigned exponent=24-__builtin_clz(x);
  return uint8_t(~((sample<0?128u:0u)|(exponent<<4)|((x>>(exponent+3))&15)));
}
// Mirror the delay line so each FIR inner loop walks contiguous memory.
template<int N> struct History {
  int16_t buf[N*2]{};
  int pos=0;
  const int16_t *push(int16_t x){
    if(!pos)pos=N;
    --pos;buf[pos]=buf[pos+N]=x;
    return buf+pos;
  }
};
struct Input {
  History<21> history;
  void interpolate(uint8_t code,int16_t *out){
    auto src=history.push(decode(code));
    for(unsigned phase=0;phase<3;++phase){
      int sum=0;
      for(unsigned j=0,k=phase;k<61;++j,k+=3)sum+=src[j]*fir[k];
      out[phase]=scale(sum*3);
    }
  }
};
struct Output {
  History<61> history;
  uint8_t decimate(const int16_t *src){
    history.push(*src++);history.push(*src++);
    auto in=history.push(*src);
    int sum=0;
    for(unsigned i=0;i<61;++i)sum+=in[i]*fir[i];
    return encode(scale(sum));
  }
};
}
