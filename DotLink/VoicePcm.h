#pragma once
// Shared, TU-private PCMU stream and physical lever detector. The enclosing
// audio owner supplies enabled, audioStop() and wipeRam(). Keep one instance.
uint8_t encode(int sample) {
 unsigned sign=sample<0?0x80:0;
 unsigned x=min(32635,abs(sample))+132;
 int exponent=24-__builtin_clz(x);
 unsigned mag=(x>>(exponent+3))&15;
 return uint8_t(~(sign|(exponent<<4)|mag));
}
// Dot playback only. Double quiet PCMU samples, then approach full scale
// smoothly. Both segments meet at 8192 with value 16384 and slope 2.
// The largest possible input (32124) still leaves over 4000 counts free.
static inline __attribute__((always_inline)) int16_t speakerSample(uint8_t code){
 unsigned x=uint8_t(~code);
 unsigned mag=(((x&15)*8+132)<<((x>>4)&7))-132;
 int val=mag<=8192 ? mag*2 : 32768u-(1u<<27)/mag;
 return (x&128)?-val:val;
}
// One SCO callback and one RTP task per direction. The producer publishes a
// whole burst with one release store. Limit delays to integral 5 ms blocks.
template<size_t N> struct Samples {
 std::atomic<uint32_t> rd{0},wr{0};
 uint8_t *const data;
 explicit Samples(uint8_t *storage):data(storage){}
 // Each statistic belongs to one side and is sampled only after SCO stops.
 uint32_t dropped=0,under=0,trimmed=0,peak=0;
 void putBurst(const uint8_t* src,unsigned n){
   uint32_t w=wr.load(std::memory_order_relaxed),r=rd.load(std::memory_order_acquire);
   if(n>N || n>N-(w-r)){dropped+=n;return;}
   unsigned pos=w%N,first=min(n,unsigned(N-pos));
   memcpy(data+pos,src,first);
   if(n>first)memcpy(data,src+first,n-first);
   peak=max(peak,w-r+n);
   wr.store(w+n,std::memory_order_release);
 }
 unsigned take(uint8_t *dst,unsigned n,unsigned limit,unsigned target,bool& primed,unsigned prefill){
   uint32_t r=rd.load(std::memory_order_relaxed),w=wr.load(std::memory_order_acquire);
   unsigned available=w-r;
   if(!primed && available<prefill)return 0;
   primed=true;
   if(available>limit){
     unsigned skip=(available-target)/40*40;
     r+=skip;available-=skip;trimmed+=skip;
   }
   unsigned used=min(n,available);
   unsigned pos=r%N,first=min(used,unsigned(N-pos));
   if(first)memcpy(dst,data+pos,first);
   if(used>first)memcpy(dst+first,data,used-first);
   rd.store(r+used,std::memory_order_release);
   if(used<n){under+=n-used;primed=false;}
   return used;
 }
 void clear(){wipeRam(data,N);rd=wr=0;}
};
// Only the byte arrays go into the spare 8-bit RTC SLOW region. Keep
// cross-core atomics in DRAM, with no DMA touching the RTC arrays.
// Initialized on boot (not RTC_NOINIT) and wiped when the stream closes.
// 8 samples/ms. Live can receive speech as soon as the handset opens.
// The older transports start accumulating during the two local notes.
// The reserve absorbs late bursts, without lengthening those notes or the
// microphone path. A long stall must not create an unbounded delayed echo.
constexpr unsigned noteEnd=3300,playReserve=960,playLimit=1440,playTarget=1120;
alignas(4) static RTC_SLOW_ATTR uint8_t sampleBytes[640+1920]={};
Samples<640> up(sampleBytes);
Samples<1920> down(sampleBytes+640);
bool playPrimed=false,sendPrimed=false;
uint32_t lastRx=0,gapMs=0,starves=0,padded=0;
int lastPcm=0;
std::atomic<uint32_t> captured{0},played{0},micActivity{0},fromDot{0};
std::atomic<uint32_t> rendered{0},audible{0};
static const int8_t sine64[64]={
  0,12,25,37,49,60,71,81,90,98,106,112,117,122,125,126,127,126,125,122,117,112,106,98,90,81,71,60,49,37,25,12,
  0,-12,-25,-37,-49,-60,-71,-81,-90,-98,-106,-112,-117,-122,-125,-126,-127,-126,-125,-122,-117,-112,-106,-98,-90,-81,-71,-60,-49,-37,-25,-12
};
// 5 ms quadrature windows. Controls travel only over the existing paired
// SCO link. They are discarded here, never put in the outbound voice FIFO.
std::atomic<bool> authorized{false}, leverStop{false};
struct LocalControl {
  int16_t block[40];
  unsigned pos=0,starts=0,stops=0,quiet=0;
  static int64_t squared64(int32_t v){return int64_t(v)*v;}
  void processBlock(){
    int32_t bin[8];
    int64_t power=0;
    for(int k=0;k<8;++k){
      int a=block[k],b=block[k+8],c=block[k+16],d=block[k+24],e=block[k+32];
      bin[k]=a+b+c+d+e;
      // The largest square is 2^30. Up to three fit in uint32_t.
      // Widen each partial sum before adding to the full 40-sample power.
      power+=uint32_t(a*a)+uint32_t(b*b)+uint32_t(c*c);
      power+=uint32_t(d*d)+uint32_t(e*e);
    }
    bool halt=false,arm=false;
    if(power>40*200*200){
      int32_t a=bin[0]-bin[4],b=bin[1]-bin[5],c=bin[2]-bin[6],d=bin[3]-bin[7];
      int64_t ring=squared64(a+(b-d)*181/256)+squared64(c+(b+d)*181/256);
      int64_t end=squared64(bin[0]+bin[4]-bin[2]-bin[6])+squared64(bin[1]+bin[5]-bin[3]-bin[7]);
      halt=end>power*10;
      arm=ring>power*9;
    }
    if(halt)stops+=2;
    else if(stops)--stops;
    if(stops>=12){leverStop=true;audioStop();return;}
    if(!authorized.load()){
      if(arm){starts++;quiet=0;}
      else if(starts>=6 && !stops && ++quiet>=14)authorized=true;
      return;
    }
#ifdef DITOO_LIVE
    // authorizedNow() gates UART and output. Do not lose the start of an
    // interruption while waiting for a welcome that has no fixed duration.
    if(played.load() && enabled.load()){
#else
    if(played.load()>=4000 && enabled.load()){
#endif
      uint8_t burst[40];
      if(!halt && !stops && !arm){
        for(int i=0;i<40;i++)burst[i]=encode(block[i]);
      }else memset(burst,255,sizeof(burst));
      up.putBurst(burst,sizeof(burst));
    }
  }
} control;
// Keep the SCO routines in instruction RAM while the network and codec
// share the flash cache. Normal task callbacks, never invoked as ISRs.
void IRAM_ATTR incoming(const uint8_t* pcm,uint32_t bytes){
 if(!enabled.load())return;
 uint32_t loud=0;
 // SCO and ESP32 are little endian. memcpy also accepts unaligned PCM.
 // Keep partial windows across callbacks and ignore any odd trailing byte.
 for(unsigned remaining=bytes/2;remaining;){
    unsigned count=min(remaining,40u-control.pos);
    int16_t *dst=control.block+control.pos;
    memcpy(dst,pcm,count*sizeof(*dst));
    for(unsigned j=0;j<count;++j)loud+=abs(int(dst[j]))>125;
    control.pos+=count;
    pcm+=count*sizeof(*dst);
    remaining-=count;
    if(control.pos==40){control.pos=0;control.processBlock();}
 }
 // Use the atomic primitives directly. Keep sequential consistency.
 captured.fetch_add(bytes/2);micActivity.fetch_add(loud);
}
uint32_t IRAM_ATTR outgoing(uint8_t* buf,uint32_t bytes){
 memset(buf,0,bytes);
 if(!enabled.load() || !authorized.load())return bytes;
 unsigned n=played.load(),used=0,signal=0;
 unsigned i=0;
#ifndef DITOO_LIVE
 for(;i+1<bytes && n<noteEnd;i+=2,++n){
   int pos=int(n)-(n<1700?400:1900);
   if(pos>=0 && pos<990){
     int edge=min(min(pos,990-pos),160);
     int v=15*sine64[(n*(n<1700?6:8))&63]*edge/160;
     buf[i]=uint8_t(v);buf[i+1]=uint8_t(uint16_t(v)>>8);
   }
 }
#endif
 while(i+1<bytes) {
   uint8_t chunk[120];
   unsigned want=min(120u,unsigned((bytes-i)/2));
   const bool running=playPrimed;
   unsigned got=down.take(chunk,want,playLimit,playTarget,playPrimed,playReserve);
   for(unsigned j=0;j<got;j++){
     int16_t v=speakerSample(chunk[j]);
     // Ramp only the first millisecond after a real interruption.
     if(!running && starves && j<8)v=(v*int(j+1))/8;
     if(abs(v)>125)++signal;
     buf[i+2*j]=uint8_t(v);buf[i+2*j+1]=uint8_t(uint16_t(v)>>8);
     if(j+1==got)lastPcm=v;
   }
   if(got<want){
     if(running || got){
       ++starves;
       for(unsigned k=0;k<8 && got+k<want;k++){
         int v=lastPcm*(7-int(k))/8;
         buf[i+2*(got+k)]=uint8_t(v);buf[i+2*(got+k)+1]=uint8_t(uint16_t(v)>>8);
       }
       lastPcm=0;
     }
     if(starves)padded+=want-got;
   }
   i+=2*want;n+=want;used+=got;
 }
 if(used)rendered.fetch_add(used);
 if(signal)audible.fetch_add(signal);
 played.store(n);return bytes;
}
