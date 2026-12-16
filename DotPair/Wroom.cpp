#include "Pair.h"
#include "PairVoice.h"
#include "bridge.h"
#include "classic.h"
#include <esp32-hal-alloc-bt-classic-mem.h>
#include <esp32-hal-bt.h>
#include <esp_bt_main.h>

namespace pairlink {
static bool started=false;
static uint32_t pollAt=0,backoff=0;
static std::atomic<uint32_t> menuOk{0},menuFail{0},lastView{255},flags{0};
static uint16_t finished=0;
static uint8_t outcome=0;
static bool primed=false;
#ifdef DITOO_LIVE
static uint32_t pullAt;
static bool supported,draining;
uint32_t boardDelay(){return draining?1:5;}
static std::atomic<uint32_t> pulls{0},missed{0};
static void pullWake(uint32_t now){
  if(!supported || !classicLinked() || !linked || !(peerFlags&WakeNet) ||
     testing || menuAudioActive()){wakeCancel();return;}
  uint32_t hit=wakeConfirmed();
  if(!hit && int32_t(now-pullAt)<0)return;
  WakeReply r{};
  if(!classicWake(hit,r)){
    ++missed;wakeCancel();pullAt=millis()+500;
    return;
  }
  ++pulls;
  if(hit || r.state==3){wakeCancel();supported=false;pollAt=0;return;}
  if(r.state==2){
    for(unsigned i=0;i<r.count;i++)wakeForward(r.id,r.seq+i,r.blocks[i]);
    draining=r.count==3;
    pullAt=millis()+(r.count==3?0:15);
  }else{
    if(!r.state)wakeCancel();
    pullAt=millis()+(r.state?165:500);
  }
}
#endif
static std::atomic<uint32_t> lastMic{0},lastPlayed{0},lastReturned{0},lastMs{0},lastEnd{0};
static std::atomic<uint32_t> acceptedMs{0},scoMs{0},markerMs{0},readyMs{0};
static bool available(){
#ifdef DITOO_LIVE
  if(!(peerFlags&LiveApi))return false;
#else
  if(peerFlags&LiveApi)return false;
#endif
  return linked && (peerFlags&Wifi) && !(peerFlags&Loopback) && menuHeadsetReady() && !testing;
}
static bool onPage(uint16_t ticket){
  uint8_t page=0;uint16_t answer=0;
  // Keep the accepted ticket throughout setup and SCO. Sending result=0
  // here would clear Ditoo's in-band permission and hangup marker.
  if(!classicPoll(3,ticket,3,page,answer)){
    ++menuFail;return false;
  }
  ++menuOk;lastView=page;
  return ticket==answer && (page==9 || page==10);
}
static bool call(uint16_t ticket){
  using namespace pairvoice;
  const uint32_t start=millis();
  lastEnd=lastMic=lastPlayed=lastReturned=lastMs=0;
  acceptedMs=scoMs=markerMs=readyMs=0;
  delay(280);
  if(!available() || !onPage(ticket) || !available()){lastEnd=1;return false;}
  // Accepted reserves this ticket on S3. Ready is a separate, later event.
  // Overlap SCO startup and the in-band marker with the RTC negotiation.
  failed=false;ready=false;accepted=false;requested=true;
  uint32_t sent=millis();
  while(linked && !failed && requested && !accepted && millis()-sent<500)delay(2);
  if(!linked || failed || !accepted || !requested || !menuHeadsetReady() ||
     (millis()-sent>150 && !onPage(ticket))){
    requested=false;lastEnd=3;return false;
  }
  acceptedMs=millis()-start;
  begin();
  audioCheck(false);
  uint32_t opened=0,progress=0,prevIn=0,prevOut=0;
  uint32_t poll=millis()+220;
  while(audioBusy()){
    audioStep();
    uint32_t now=millis();
    flags=(classicLinked()?Spp:0)|(menuAudioActive()?Sco:0);
    if(hungUp()){lastEnd=4;break;}
    if(goodbye && lastMs){lastEnd=11;break;}
    if(!linked || failed || !requested || !accepted || !classicLinked()){lastEnd=5;break;}
    if(!opened && inCount()){opened=now;scoMs=now-start;}
    if(!markerMs && markerSeen())markerMs=now-start;
    if(!readyMs && ready)readyMs=now-start;
    if(opened && !markerSeen() && now-opened>=3400){lastEnd=6;break;}
    if(!lastMs && now-start>=setupTimeout+500){lastEnd=2;break;}
    if(!lastMs && ready && markerSeen()){
      // Reconfirm after BOTH branches finish. Until here the audio output
      // is silent, and neither speech nor silence packets cross the UART.
      if(!onPage(ticket) || !linked || millis()-start>=setupTimeout+500 || !releaseAudio()){
        lastEnd=hungUp()?4:9;break;
      }
      now=millis();poll=now+250;
      lastMs=now-start;progress=now;prevIn=inCount();prevOut=outCount();
    }
    if(lastMs && now-progress>=1500){
      if(inCount()==prevIn || outCount()==prevOut){lastEnd=7;break;}
      progress=now;prevIn=inCount();prevOut=outCount();
    }
#ifndef DITOO_LIVE
    if(lastMs && now-start-lastMs>=12000){lastEnd=8;break;}
#endif
    if(int32_t(now-poll)>=0){
      if(!onPage(ticket)){lastEnd=9;break;}
      poll=millis()+250;
    }
    delay(5);
  }
  mute();requested=false;
  if(audioBusy())audioStop();
  while(audioBusy()){audioStep();delay(5);}
  // Both realtime callbacks have drained. A new ticket cannot inherit PCM.
  for(unsigned i=0;testing && i<120;++i)delay(5);
  lastMic=inCount();lastPlayed=outCount();lastReturned=returned();
  end();
  if(!lastEnd)lastEnd=10;
  return !failed && lastMs && lastReturned>=800 &&
         (lastEnd==4 || lastEnd==8 || lastEnd==9 || lastEnd==11);
}
uint32_t boardFlags(){
  uint32_t bits=flags.load();
#ifdef DITOO_LIVE
  bits|=SpokenWelcome;
#endif
  if(lastView==1 && (bits&(Spp|Slc|Sco))==(Spp|Slc))bits|=Face;
  return bits;
}
void boardInfo(){
#ifdef DITOO_LIVE
  Serial.printf("PAIR POLL wake=%u missed=%u\n",pulls.load(),missed.load());
  classicWakeInfo();
#endif
  Serial.printf("PAIR BT spp=%d slc=%d sco=%d view=%u ok=%u fail=%u\n",
    !!(flags&Spp),!!(flags&Slc),!!(flags&Sco),lastView.load(),menuOk.load(),menuFail.load());
  Serial.printf("PAIR VOICE mic=%u played=%u returned=%u ready_ms=%u end=%u\n",
    lastMic.load(),lastPlayed.load(),lastReturned.load(),lastMs.load(),lastEnd.load());
  Serial.printf("PAIR STARTUP accepted_ms=%u sco_ms=%u marker_ms=%u rtc_ms=%u\n",
    acceptedMs.load(),scoMs.load(),markerMs.load(),readyMs.load());
  pairvoice::report();
}
void boardBegin(){
  btMemRelease(BT_MODE_BLE);
  started=btStartMode(BT_MODE_CLASSIC_BT) && esp_bluedroid_init()==ESP_OK &&
          esp_bluedroid_enable()==ESP_OK && audioBegin() && classicInit();
  Serial.printf("PAIR BT init=%u\n",unsigned(started));
}
void boardStep(){
#ifdef DITOO_LIVE
  draining=false;
#endif
  if(!started)return;
  flags=(classicLinked()?Spp:0)|(menuHeadsetReady()?Slc:0)|(menuAudioActive()?Sco:0);
  uint32_t now=millis();
  if(int32_t(now-pollAt)<0){
#ifdef DITOO_LIVE
    pullWake(now);
#endif
    return;
  }
  if(!classicLinked())primed=false;
  auto joined=classicJoin();
  if(joined==JoinResult::Waiting){pollAt=now+35;return;}
  if(joined!=JoinResult::Connected){
    ++menuFail;classicDisconnect();
    backoff=min<uint32_t>(30000,backoff?backoff*2:2500);pollAt=millis()+backoff;
    return;
  }
  maintainMenuHeadset();
  uint8_t view=0;uint16_t tag=0;
  // A fresh lever ticket must follow an observed ready face.
  if(!classicPoll(available()?3:0,finished,outcome,view,tag)){
    ++menuFail;primed=false;classicDisconnect();pollAt=millis()+1200;return;
  }
  ++menuOk;backoff=0;lastView=view;
  // The speaker restarts ticket numbering at one on power-up. A terminal
  // ACK belongs to its page only. Retire it before priming the next action,
  // even when WROOM stayed powered through a speaker reboot.
  if(view<=3 || view==6){finished=0;outcome=0;}
#ifdef DITOO_LIVE
  // Ditoo 1.14 also offers D2WK on passive pages. Keep the actual view
  // for the lever handshake. A pending action always owns its full ticket.
  const bool wakePage=tag==0x574b && view!=4 && view!=7 && view!=9 && menuHeadsetReady();
  if(wakePage && !supported)pullAt=millis();
  supported=wakePage;
  if(!supported)wakeCancel();
  // A result page may outlive this gateway. Close its old ticket without
  // replaying an action. A completed page advertising D2WK is already idle.
  if((view==5 || view==8 || view==10) && tag && tag!=0x574b && tag!=finished){
    finished=tag;outcome=2;
  }
#endif
  pollAt=millis()+(view==1?120:view?200:950);
  if(view==1){primed=available();return;}
  if(view!=9)primed=false;
  if(!tag || tag==finished || (view!=4 && view!=7 && view!=9))return;
  finished=tag;outcome=2;
  if(testing)return;
  if(view==9){
    bool canStart=primed && available();primed=false;
    if(canStart)outcome=call(tag)?1:2;
    // Send the terminal result and renew the wake lease as soon as SCO drains.
    pollAt=millis();
    return;
  }
  if(view==7){
    audioCheck(false);
    while(audioBusy()){audioStep();delay(10);}
    outcome=audioVerified()?1:2;
  }else if(view==4){
    if(classicDisconnect() && parkMenuHeadset())outcome=playCheck()?1:2;
  }
}
}
void showStatusPage(){pairlink::pollAt=0;}
