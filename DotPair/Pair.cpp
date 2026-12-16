#include "Pair.h"
#include "WireLink.h"
#if CONFIG_IDF_TARGET_ESP32
#include "paired.h"
#endif
#include <esp_system.h>
#if CONFIG_IDF_TARGET_ESP32S3
#ifdef DITOO_LIVE
#include "LiveCall.h"
#include "Wake.h"
#include "WakeCodec.h"
namespace looprtc=livecall;
#else
#include "RtcLoop.h"
#endif
#else
#include "PairVoice.h"
#endif
namespace pairlink {
#if CONFIG_IDF_TARGET_ESP32
constexpr bool gateway=false;
static Wire line(Serial2);
constexpr int rxPin=16,txPin=17;
#elif CONFIG_IDF_TARGET_ESP32S3
constexpr bool gateway=true;
static Wire line(Serial1);
constexpr int rxPin=6,txPin=11;
#else
#error Wrong target
#endif
std::atomic<bool> linked{false},testing{false};
std::atomic<uint32_t> peerFlags{0};
static uint32_t boot,remote,lastSeen,lastAck,lastBeat,beat=0,stamp=0,avgPing,maxPing,pings;
static bool witnessed=false,haveAck=false;
static uint64_t active=0,closed=0;
enum class Stage { Idle,Requested,Streaming,Stopping };
static Stage stage=Stage::Idle;
static constexpr uint32_t total=4500;
static uint32_t seq=0,seen=0,bad=0,started=0,due=0,lastRetry=0,retries=0;
static uint32_t serialLate=0,maxLate=0,rttSum=0,rttMax=0,sentAt[16]={};
static uint8_t joined[160];
static bool success=false;
static bool voice=false;
static uint32_t lastAudio=0;
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32
// Only the link task owns the UART. The SPP task publishes groups of up
// to three frames, which we drain at most once per 3 ms, below UART capacity.
struct WakePacket {uint32_t id,seq,at;uint8_t audio[156];};
static WakePacket burst[12];
static std::atomic<uint32_t> put{0},take{0},current{0},confirmed{0},dropped{0};
static uint32_t wakeTx=0,wakeHits=0;
void wakeCancel(){current=0;confirmed=0;}
void wakeForward(uint32_t id,uint16_t number,const uint8_t *block){
  if(!id)return;
  if(!number){confirmed=0;current=id;}
  if(current!=id)return;
  uint32_t slot=put.load();
  if(slot-take>=12){++dropped;wakeCancel();return;}
  WakePacket &w=burst[slot%12];
  w.id=id;w.seq=number;w.at=millis();memcpy(w.audio,block,sizeof(w.audio));put=slot+1;
}
uint32_t wakeConfirmed(){
  uint32_t id=confirmed.exchange(0);
  return id==current?id:0;
}
static void drainWake(uint32_t now){
  static uint32_t last=0;
  auto slot=take.load();
  if(slot==put || now-last<3)return;
  const WakePacket &p=burst[slot%12];
  if(linked && (peerFlags&WakeNet) && !active && !pairvoice::requested &&
     p.id==current && millis()-p.at<250){
    if(!line.send(Kind::WakeAudio,(uint64_t(boot)<<32)|p.id,p.seq,remote,p.audio,sizeof(p.audio)))return;
    ++wakeTx;last=now;
  }
  take=slot+1;
}
#endif
static bool deferInfo=false;
#if CONFIG_IDF_TARGET_ESP32S3
static bool throughRtc=false;
#endif
static bool elapsed(uint32_t now,uint32_t last,uint32_t ms){return now-last>=ms;}
static void report(){
  Serial.printf("PAIR TEST role=%s sent=%u received=%u mismatch=%u max_us=%u mean_us=%u late=%u worst_ms=%u pass=%d\n",
    gateway?"S3":"BT",seq,seen,bad,rttMax,seen?rttSum/seen:0,serialLate,maxLate,int(success));
}
static void info(){
  Serial.printf("PAIR INFO role=%s rxpin=%u txpin=%u baud=%u up=%u linked=%d local=%u remote=%u tx=%u rx=%u invalid=%u crc=%u busy=%u rtt_us=%u max_us=%u test=%d heap=%u block=%u floor=%u stack=%u\n",
    gateway?"S3":"BT",rxPin,txPin,baud,millis(),int(linked.load()),boardFlags(),peerFlags.load(),
    line.tx,line.rx,line.invalid,line.crcErrors,line.busy,pings?avgPing/pings:0,maxPing,int(testing.load()),
    ESP.getFreeHeap(),ESP.getMaxAllocHeap(),ESP.getMinFreeHeap(),uxTaskGetStackHighWaterMark(nullptr));
  boardInfo();report();
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32
  Serial.printf("PAIR WAKE sent=%u drops=%u hits=%u\n",wakeTx,dropped.load(),wakeHits);
#endif
}
static void finish(bool ok){
#if CONFIG_IDF_TARGET_ESP32S3
  if(throughRtc)looprtc::stop();
  throughRtc=false;
#else
  if(voice){
    pairvoice::mute();pairvoice::ready=false;pairvoice::accepted=false;
    if(pairvoice::requested)pairvoice::failed=true;
    pairvoice::requested=false;
  }
#endif
  voice=false;closed=active;active=0;stage=Stage::Idle;success=ok;testing=false;
  memset(joined,0,sizeof(joined));report();
}
static void lost(){
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32
  wakeCancel();
#endif
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32S3
  wake::reset();
#endif
  haveAck=false;witnessed=false;linked=false;peerFlags=0;
  if(active)finish(false);
#if CONFIG_IDF_TARGET_ESP32S3
  looprtc::stop();
#endif
}
static void resetTest(uint64_t id,bool isVoice=false){
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32S3
  wake::reset();
#endif
  seq=seen=bad=serialLate=maxLate=rttSum=rttMax=retries=0;
  success=false;active=id;testing=true;started=millis();voice=isVoice;lastAudio=started;
  lastRetry=started-100;
}
// Deterministic pseudo-audio including zero bytes. Neither board requests SCO for SIM.
static void pattern(uint8_t* dst,uint32_t index){
  uint32_t x=index*0x9e3779b9u+0xc7453bu;
  for(unsigned i=0;i<80;i++){x^=x<<13;x^=x>>17;x^=x<<5;dst[i]=x;}
  dst[index%80]=0;
}
static void sendControl(Kind kind){
  lastRetry=millis();++retries;
  line.send(kind,active,remote,boot);
}
static void stop(){
#if CONFIG_IDF_TARGET_ESP32
  if(voice){pairvoice::mute();pairvoice::ready=false;pairvoice::requested=false;}
#endif
  stage=Stage::Stopping;retries=0;sendControl(Kind::Stop);
}
static void handle(Frame &f){
  uint32_t now=millis();
  if(f.type==Kind::Ping && !f.id && f.len==9 && f.bytes[0]==uint8_t(!gateway)){
    uint32_t nonce=get32(f.bytes+1);
    if(!nonce)return;
    if(remote!=nonce){lost();remote=nonce;}
    lastSeen=now;witnessed=true;peerFlags=get32(f.bytes+5);
    line.send(Kind::Pong,0,f.seq,nonce,f.bytes+1,4);
    return;
  }
  if(f.type==Kind::Pong && !f.id && f.len==4 && f.seq==beat && f.sample==boot && get32(f.bytes)==boot && witnessed){
    haveAck=true;lastAck=now;
    uint32_t us=micros()-stamp;
    if(pings>=256){avgPing=maxPing=pings=0;}
    ++pings;avgPing+=us;maxPing=max(maxPing,us);
    linked=now-lastSeen<1000;return;
  }
  if(!f.id || !linked)return;
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32
  if(f.type==Kind::WakeHit){
    if(!active && !pairvoice::requested && (peerFlags&WakeNet) && f.sample==remote &&
       uint32_t(f.id>>32)==boot && !f.len && uint32_t(f.id)==current && uint32_t(f.id)){
      confirmed=uint32_t(f.id);++wakeHits;
    }
    return;
  }
#endif
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32S3
  if(f.type==Kind::WakeAudio){
    if(!active && uint32_t(f.id>>32)==remote && f.sample==boot && f.len==WK_BYTES &&
       wake::feed(f.id,f.seq,f.bytes))line.send(Kind::WakeHit,f.id,f.seq,boot);
    return;
  }
#endif
  bool ctl=!f.len && f.seq==boot && f.sample==remote;
  if(gateway && ctl && (f.type==Kind::Test || f.type==voiceRequest)){
    if(f.id==closed || (active && active!=f.id) || uint32_t(f.id>>32)!=remote)return;
    if(!active){
      resetTest(f.id,f.type==voiceRequest);stage=Stage::Streaming;
#if CONFIG_IDF_TARGET_ESP32S3
#ifdef DITOO_LIVE
      throughRtc=voice && (boardFlags()&Wifi) && livecall::start();
#else
      throughRtc=voice?((boardFlags()&Wifi) && looprtc::prepare(true)):looprtc::ready();
#endif
      if(voice && !throughRtc){
        line.send(Kind::Reject,active,remote,boot);finish(false);return;
      }
#endif
    }
    if(voice!=(f.type==voiceRequest))return;
    line.send(Kind::Accepted,active,remote,boot);
    return;
  }
  if(gateway && ctl && f.type==Kind::Stop && (f.id==closed || f.id==active)){
    if(active==f.id)finish((voice?(seen>0 && seq>0):(seen==total && seq==total/2)) && !bad);
    line.send(Kind::Ended,f.id,remote,boot);
    return;
  }
  if(f.id!=active)return;
  if(!gateway && ctl && f.type==Kind::Reject){finish(false);return;}
  if(!gateway && ctl && f.type==Kind::Accepted && stage==Stage::Requested){
#if CONFIG_IDF_TARGET_ESP32
    if(voice && pairvoice::requested)pairvoice::accepted=true;
#endif
    due=now;stage=Stage::Streaming;return;
  }
  if(!gateway && ctl && f.type==Kind::Ended && stage==Stage::Stopping){
    finish((voice?(seq>0 && seen>0):(seq==total && seen==total/2)) && !bad);return;
  }
  if(stage!=Stage::Streaming)return;
#if CONFIG_IDF_TARGET_ESP32
  if(voice && ctl && f.type==Kind::Ready && pairvoice::requested){
    pairvoice::ready=true;return;
  }
#ifdef DITOO_LIVE
  // The SCO owner closes the handset, as for the lever. Only this live
  // ticket with both boot nonces and an open audio gate may request it.
  if(voice && ctl && f.type==Kind::Goodbye && pairvoice::authorizedNow()){
    pairvoice::goodbye=true;return;
  }
#endif
#endif
  uint8_t ref[80];
  if(gateway && f.type==Kind::Up && f.len==80 && (voice || f.seq<total)){
    if(!voice)pattern(ref,f.seq);
    if(f.seq!=seen || f.sample!=f.seq*80 || (!voice && memcmp(ref,f.bytes,80)))++bad;
    if(voice && bad){line.send(Kind::Reject,active,remote,boot);finish(false);return;}
    lastAudio=now;
    ++seen;
    memcpy(joined+80*(f.seq&1),f.bytes,80);
    if(f.seq&1){
#if CONFIG_IDF_TARGET_ESP32S3
      if(throughRtc){
#ifdef DITOO_LIVE
        // Keep both clocks tied to WROOM. Silence still acknowledges every
        // pair of frames even if the model has nothing to say.
        livecall::exchange(joined);
        if(!line.send(Kind::Down,active,seq,seq*160,joined,160)){
          line.send(Kind::Reject,active,remote,boot);finish(false);return;
        }
        ++seq;
#else
        if(!looprtc::submit(joined))++bad;
#endif
        return;
      }
#endif
      if(!line.send(Kind::Down,active,f.seq/2,(f.seq/2)*160,joined,160))++bad;
      ++seq;
    }
  }else if(!gateway && f.type==Kind::Down && f.len==160 && (voice || f.seq<total/2)){
    if(f.seq!=seen || f.sample!=f.seq*160)++bad;
#if CONFIG_IDF_TARGET_ESP32
    if(voice){
      if(bad){pairvoice::failed=true;stop();return;}
      pairvoice::feed(f.bytes);lastAudio=now;++seen;return;
    }
#endif
    for(unsigned i=0;i<2;++i){
      pattern(ref,2*f.seq+i);
      if(memcmp(ref,f.bytes+i*80,80))++bad;
    }
    uint32_t rtt=micros()-sentAt[f.seq%16];
    rttSum+=rtt;rttMax=max(rttMax,rtt);
    ++seen;
    if(seen==total/2)stop();
  }
}
static void usb(){
  static char cmd[12];static size_t n=0;
  for(unsigned i=0;i<32 && Serial.available();++i){
    int c=Serial.read();
    if(c<0)break;
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32S3
    if(livecall::consume(c))continue;
#endif
    if(c=='\r' || c=='\n'){
      if(n && n<sizeof(cmd)){
        cmd[n]=0;
        if(!strcmp(cmd,"INFO"))deferInfo=true;
#if CONFIG_IDF_TARGET_ESP32
        if(!active && !strcmp(cmd,"BTADDR"))printBridgeAddress();
#endif
#if CONFIG_IDF_TARGET_ESP32S3
#ifdef DITOO_LIVE
        if(!active)livecall::command(cmd);
        if(!strcmp(cmd,"STOP") && active){
          line.send(Kind::Reject,active,remote,boot);finish(false);
        }
#else
        if(!strcmp(cmd,"RTC") && !active){
          Serial.printf("PAIR PREPARE rtc=%d\n",int(linked && (boardFlags()&Wifi) && looprtc::prepare()));
        }
        if(!strcmp(cmd,"STOP") && !active)looprtc::stop();
#endif
#endif
        if(!gateway && !strcmp(cmd,"SIM")){
          if(!active && linked && !(boardFlags()&Sco)){
            resetTest(uint64_t(boot)<<32 | esp_random());
            stage=Stage::Requested;sendControl(Kind::Test);
            Serial.println("PAIR START local=1");
          }else Serial.println("PAIR BUSY");
        }
        if(!gateway && !strcmp(cmd,"STOP") && active)stop();
      }
      n=0;
    }else if(n<sizeof(cmd)){if(c<32 || c>126)n=sizeof(cmd);else cmd[n++]=char(c);}
  }
}
bool linkBegin(){
  boot=esp_random()|1;lastBeat=millis()-250;
  return line.begin(rxPin,txPin);
}
void linkStep(){
  line.receive(handle);
  uint32_t now=millis();
  if(linked && (!haveAck || elapsed(now,lastSeen,1000) || elapsed(now,lastAck,1000)))lost();
  if(elapsed(now,lastBeat,250)){
    lastBeat=now;uint8_t data[9]={uint8_t(gateway)};
    put32(data+1,boot);put32(data+5,boardFlags());
    stamp=micros();line.send(Kind::Ping,0,++beat,boot,data,9);
  }
  usb();
  // Avoid blocking the 10 ms source on USB UART backpressure.
  if(!active && deferInfo){deferInfo=false;info();}
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32
  drainWake(now);
#endif
#if CONFIG_IDF_TARGET_ESP32
  if(!active && pairvoice::requested && linked){
    resetTest(uint64_t(boot)<<32 | esp_random(),true);
    stage=Stage::Requested;sendControl(voiceRequest);
  }
  if(voice && stage!=Stage::Stopping && !pairvoice::requested){stop();return;}
#elif !defined(DITOO_LIVE)
  if(!active)looprtc::standby(linked && (peerFlags&Face) && (boardFlags()&Wifi));
#endif
  if(!active)return;
  now=millis();
  if(!voice && elapsed(now,started,50000)){finish(false);return;}
  if(gateway){
#if CONFIG_IDF_TARGET_ESP32S3
    if(throughRtc){
      if(voice){
        if(looprtc::failed() || !(boardFlags()&Wifi) ||
           (!looprtc::ready() && seen) || (!seen && elapsed(now,started,setupTimeout))){
          line.send(Kind::Reject,active,remote,boot);finish(false);return;
        }
        if(!seen && looprtc::ready() && elapsed(now,lastRetry,100)){
          lastRetry=now;line.send(Kind::Ready,active,remote,boot);
        }
        if(seen && elapsed(now,lastAudio,1500)){
          line.send(Kind::Reject,active,remote,boot);finish(false);return;
        }
#ifdef DITOO_LIVE
        // Stop is also the acknowledgement of Goodbye. Reuse its bounded
        // retry budget. Never let a missing peer leave a billable call open.
        if(seen && livecall::ending(now) && (!retries || elapsed(now,lastRetry,120))){
          if(retries>=3){line.send(Kind::Reject,active,remote,boot);finish(false);return;}
          sendControl(Kind::Goodbye);
        }
#endif
      }
#ifndef DITOO_LIVE
      looprtc::Block b;
      if(looprtc::take(b)){
        if(!line.send(Kind::Down,active,seq,seq*160,b.bytes,160))++bad;
        ++seq;
      }
#endif
    }
#endif
    return;
  }
  if(stage==Stage::Requested || stage==Stage::Stopping){
    if(elapsed(now,lastRetry,120)){
      if(retries>=3)finish(false);
      else sendControl(stage==Stage::Requested?(voice?voiceRequest:Kind::Test):Kind::Stop);
    }
    return;
  }
#if CONFIG_IDF_TARGET_ESP32
  if(voice){
    if(!pairvoice::authorizedNow())return;
    if(seq && elapsed(now,lastAudio,1500)){pairvoice::failed=true;stop();return;}
    if(!seq){due=now;lastAudio=now;}
    if(int32_t(now-due)>=0){
      uint8_t p[80];
      unsigned n=pairvoice::take(p);if(n<80)memset(p+n,255,80-n);
      if(!pairvoice::authorizedNow())return;
      if(!line.send(Kind::Up,active,seq,seq*80,p,80)){++bad;pairvoice::failed=true;stop();return;}
      ++seq;due=(now-due>20)?now+10:due+10;
    }
    return;
  }
#endif
  if(stage==Stage::Streaming && seq<total && int32_t(now-due)>=0){
    uint32_t late=now-due;
    maxLate=max(maxLate,late);
    if(late>=8)++serialLate;
    uint8_t p[80];pattern(p,seq);
    if(seq&1)sentAt[(seq/2)%16]=micros();
    if(!line.send(Kind::Up,active,seq,seq*80,p,80))++bad;
    due=late>=20?now+10:due+10;
    ++seq;
  }else if(seq==total && int32_t(now-due)>750)stop();
}
}
