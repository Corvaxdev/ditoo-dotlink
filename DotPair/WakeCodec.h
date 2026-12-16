#pragma once
#include <stdint.h>

// 19 ms at 16 kHz. Each block carries its own IMA predictor (little endian)
// and step index so a lost frame cannot corrupt the next one.
#define WK_SAMPLES 304
#define WK_BYTES (4+WK_SAMPLES/2)
typedef struct {int sample,step;} WKCodec;
static const int16_t wk_steps[89]={
  7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,
  88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,
  598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,
  3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,
  12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767
};
static inline int wk_clip(int v){return v>32767?32767:v< -32768?-32768:v;}
static inline int wk_decode(WKCodec *s,unsigned nibble){
  int step=wk_steps[s->step], n=nibble&7;
  int diff=(step>>3)+((n&4)?step:0)+((n&2)?step>>1:0)+((n&1)?step>>2:0);
  s->sample=wk_clip(s->sample+((nibble&8)?-diff:diff));
  s->step+=n<4?-1:2*(n-3);
  if(s->step<0)s->step=0;
  if(s->step>88)s->step=88;
  return s->sample;
}
static inline unsigned wk_encode(WKCodec *s,int v){
  int diff=v-s->sample, step=wk_steps[s->step];
  unsigned n=0;
  if(diff<0){n=8;diff=-diff;}
  if(diff>=step){diff-=step;n|=4;}
  if(diff>=(step>>1)){diff-=step>>1;n|=2;}
  if(diff>=(step>>2))n|=1;
  wk_decode(s,n);
  return n;
}
