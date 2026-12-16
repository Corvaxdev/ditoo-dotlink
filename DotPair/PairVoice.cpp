#include "PairVoice.h"
#include "Pair.h"
#include <esp_attr.h>
namespace {
std::atomic<bool> enabled{false};
void wipeRam(void *p,size_t n){memset(p,0,n);}
void audioStop(){enabled=false;}
#include "VoicePcm.h"
}
namespace pairvoice {
std::atomic<bool> selected{false},requested{false},accepted{false},ready{false},failed{false};
std::atomic<bool> goodbye{false};
static std::atomic<bool> released{false};
static std::atomic<uint32_t> underIn{0},underOut{0},lostIn{0},lostOut{0},stalls{0};
#ifdef DITOO_LIVE
// Count received speech before adding any local cue. No PCM is retained.
static std::atomic<uint32_t> lastSpeech{0},firstReply{0},gap{0};
static uint32_t speechRun=0,replyRun=0;
static void measure(uint32_t samples,uint32_t loud,uint32_t position,bool reply){
  if(firstReply || !samples || !position)return;
  auto &run=reply?replyRun:speechRun;
  if(loud*5<samples){run=0;return;}
  run+=samples;
  if(reply && run>=240){
    uint32_t start=position>run?position-run:0;
    uint32_t last=lastSpeech.load();
    gap=last && start>last?start-last:0;
    firstReply=start?start:1;
  }else if(!reply && run>=240)lastSpeech=position;
}
// One window per SCO stream on its own 8 kHz clock. Do not queue or delay
// the incoming audio. A reply takes priority even during the fallback.
static constexpr unsigned noteSamples=600,secondNote=noteSamples+320;
static uint32_t cueAt=0,cueSamples=0;
static bool cueDone=false;
static void readyCue(uint8_t *out,unsigned count,unsigned start){
  if(cueDone)return;
  if(firstReply || lastSpeech || replyRun>=160 || (replyRun && start+count>cueAt) ||
     start>=cueAt+secondNote+noteSamples){
    cueDone=true;return;
  }
  if(start+count<=cueAt)return;
  for(unsigned i=0;i<count;++i){
    if(start+i<cueAt)continue;
    const unsigned pos=start+i-cueAt;
    const bool high=pos>=secondNote;
    const unsigned t=high?pos-secondNote:pos;
    if(t>=noteSamples)continue;
    const int edge=min(min(t,noteSamples-1-t),64u);
    const int v=24*sine64[(t*(high?8:6))&63]*edge/64;
    out[2*i]=uint8_t(v);out[2*i+1]=uint8_t(uint16_t(v)>>8);
    ++cueSamples;
  }
}
#endif
static bool live(){return requested && accepted && !failed;}
void begin(){
  enabled=false;released=false;authorized=false;leverStop=false;goodbye=false;control={};
  up.clear();down.clear();playPrimed=sendPrimed=false;
  up.under=up.dropped=up.trimmed=up.peak=0;
  down.under=down.dropped=down.trimmed=down.peak=0;
  captured=0;played=0;micActivity=0;fromDot=0;rendered=0;audible=0;
#ifdef DITOO_LIVE
  lastSpeech=firstReply=gap=0;speechRun=replyRun=0;
  cueAt=(pairlink::peerFlags.load() & pairlink::SpokenWelcome)?2400*8:50*8;
  cueDone=false;cueSamples=0;
#endif
  lastPcm=0;starves=padded=0;
  selected=true;enabled=true;
}
bool releaseAudio(){
  if(!enabled || !live() || !ready || leverStop)return false;
  released=true;
  return true;
}
void mute(){released=false;enabled=false;}
void end(){
  mute();selected=false;
  underIn=up.under;underOut=down.under;stalls=starves;
  lostIn=up.dropped+up.trimmed;lostOut=down.dropped+down.trimmed;
  up.clear();down.clear();control={};
}
void report(){
#ifdef DITOO_LIVE
  Serial.printf("PAIR RESPONSE speech_end_ms=%u reply_ms=%u gap_ms=%u\n",
    unsigned(lastSpeech.load()/8),unsigned(firstReply.load()/8),unsigned(gap.load()/8));
  Serial.printf("PAIR GREETING cue_at_ms=%u note_samples=%u\n",unsigned(cueAt/8),unsigned(cueSamples));
#endif
  Serial.printf("PAIR FIFO under_in=%u under_out=%u lost_in=%u lost_out=%u stalls=%u\n",
    underIn.load(),underOut.load(),lostIn.load(),lostOut.load(),stalls.load());
}
bool markerSeen(){return authorized && !leverStop;}
bool authorizedNow(){return released && ready && live() && enabled && markerSeen();}
bool hungUp(){return leverStop;}
uint32_t inCount(){return captured.load();}
uint32_t outCount(){return played.load();}
uint32_t returned(){return rendered.load();}
// Listen for control markers as soon as SCO opens. While gated, played is 0.
void input(const uint8_t* data,uint32_t bytes){
  if(!live())return;
#ifdef DITOO_LIVE
  uint32_t before=micActivity.load();
#endif
  incoming(data,bytes);
#ifdef DITOO_LIVE
  measure(bytes/2,micActivity.load()-before,played.load(),false);
#endif
}
uint32_t output(uint8_t* data,uint32_t bytes){
  if(!authorizedNow()){memset(data,0,bytes);return bytes;}
#ifdef DITOO_LIVE
  uint32_t before=audible.load();
  uint32_t n=outgoing(data,bytes);
  const unsigned end=played.load();
  measure(n/2,audible.load()-before,end,true);
  if(end>=n/2 && authorizedNow())readyCue(data,n/2,end-n/2);
  return n;
#else
  return outgoing(data,bytes);
#endif
}
unsigned take(uint8_t *bytes){
  if(!authorizedNow())return 0;
  unsigned n=up.take(bytes,80,480,240,sendPrimed,200);
  return authorizedNow()?n:0;
}
void feed(const uint8_t* b){
#ifdef DITOO_LIVE
  if(authorizedNow())down.putBurst(b,160);
#else
  if(authorizedNow() && played>=noteEnd-playReserve)down.putBurst(b,160);
#endif
}
}
