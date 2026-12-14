#include "paired.h"
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <esp_log.h>
#include <esp_sntp.h>
#include <atomic>
#include "session.h"
#include "talk.h"
#include "bridge.h"
#include <esp32-hal-bt.h>
#include <esp_system.h>

// Only a physical Ditoo lever can arm a call. A work boot is the fallback.
// A crash, power cycle or a repeated page can never re-run a command.
enum Work : uint8_t { Idle, Call, Transport, Local, Login, Negotiate, Public, Profile, Loopback, Simulation, ResumeStop };
struct NextBoot { uint32_t check; uint16_t ticket; uint8_t mode, result; };
RTC_NOINIT_ATTR static NextBoot queueItem;
// The last real media setup left 3644 B and the two-peer stress test
// left 3676 B on the main stack. Release 768 B without cutting down the
// separate controller/DTLS task stacks.
SET_LOOP_TASK_STACK_SIZE(10*1024+256);
// Wi-Fi profiles are read from the existing gateway namespace.
static std::atomic<bool> synced{false};
static bool ready=false;
RTC_NOINIT_ATTR static uint32_t synchronizedAt;
RTC_NOINIT_ATTR static uint32_t knownStation;
static constexpr uint32_t wifiMark=0x5D490000u;
static constexpr uint32_t baseline=1767225600u;
static uint8_t triesNtp=0;
static uint32_t nextNtp=0;
static void startClock(){
  esp_sntp_set_time_sync_notification_cb([](timeval *t){
    if(t && t->tv_sec>baseline){synchronizedAt=uint32_t(t->tv_sec);synced=true;}
  });
  // Try a different first server if the previous one never replied.
  // After three starts leave retry/backoff to the IDF SNTP client.
  const char *servers[]={"time.cloudflare.com","time.google.com","pool.ntp.org"};
  unsigned i=triesNtp%3;
  configTime(0,0,servers[i],servers[(i+1)%3],servers[(i+2)%3]);
  if(triesNtp<3)++triesNtp;
  nextNtp=millis()+8000;
}
// The foreground call path waits for Wi-Fi. In the idle menu a slow or
// unreachable AP must not hold up the lever or USB for the whole rotation.
struct StationSearch {
  uint32_t until=0;
  uint8_t first=0,step=0,slot=0,channel=0;
  bool pending=false,retryFirst=false;
  static bool cached(){
    return (knownStation&0xffff0000u)==wifiMark && (knownStation&255)<6;
  }
  void begin(bool useSaved,bool hint){
    WiFi.setAutoReconnect(false);
    first=useSaved?knownStation&255:0;
    if(!useSaved){
      Preferences prefs;
      if(prefs.begin("ditoobridge",true)){first=prefs.getUChar("lastnet",0)%6;prefs.end();}
    }
    channel=useSaved && hint?(knownStation>>8)&255:0;
    if(channel>13)channel=0;
    step=0;
    // On a warm idle boot, retry the former station without a channel
    // hint once after the other profiles, before the normal 30 s backoff.
    retryFirst=channel!=0;
  }
  bool next(){
    struct Station {char ssid[33]; char key[65];};
    const char *names[]={"station","station2","station3","station4","station5","station6"};
    Preferences prefs;
    if(!prefs.begin("ditoobridge",true))return false;
    while(step<6+unsigned(retryFirst)){
      slot=(first+step)%6;
      unsigned hint=(step++==0)?channel:0;
      auto key=names[slot];
      if(prefs.getBytesLength(key)!=sizeof(Station))continue;
      Station entry{};
      bool valid=prefs.getBytes(key,&entry,sizeof(entry))==sizeof(entry) &&
          entry.ssid[0] && !entry.ssid[32] && !entry.key[64] && strlen(entry.key)>=8;
      if(valid)WiFi.begin(entry.ssid,entry.key,hint);
      wipeRam(&entry,sizeof(entry));
      if(!valid)continue;
      pending=true;until=millis()+12500;
      break;
    }
    prefs.end();
    return pending;
  }
  bool expired()const{return int32_t(millis()-until)>=0;}
  void accept(){
    knownStation=wifiMark | (uint32_t(WiFi.channel())<<8) | slot;
    pending=false;
  }
  void drop(){
    WiFi.disconnect(false,false,150);
    pending=false;
  }
} wifiSearch;

static bool recentClock(){
  uint32_t now=uint32_t(time(nullptr));
  return synchronizedAt>baseline && now>=synchronizedAt && now-synchronizedAt<1800;
}
static void waitForClock(){
  for(int j=0;j<330 && !synced;j++){
    if(triesNtp<3 && int32_t(millis()-nextNtp)>=0)startClock();
    delay(50);
  }
}
static bool joinNetwork(bool idle,bool local,bool resuming) {
  bool warm=esp_reset_reason()==ESP_RST_SW && wifiSearch.cached();
  WiFi.persistent(false);
  wifiSearch.begin(warm,true);
  if(!idle)wifiSearch.retryFirst=false;
  while(wifiSearch.next()){
    uint32_t started=millis();
    while(WiFi.status()!=WL_CONNECTED && !wifiSearch.expired()){
      // Finish the same attempt from loop(), retaining its full deadline.
      if(idle && !resuming && millis()-started>=5000)return false;
      delay(50);
    }
    if(WiFi.status()==WL_CONNECTED){wifiSearch.accept();break;}
    // A scheduled cleanup boot gets one full first attempt. Continue
    // rotating from loop() instead of waiting for every absent network.
    if(idle)return false;
    wifiSearch.drop();
  }
  if(WiFi.status()!=WL_CONNECTED)return false;
  synced=warm && recentClock();
  if(local){
    Serial.printf("DL INIT warm=%d local=1 ready_ms=%u\n",warm,millis());
    return true; // Local peers use no HTTPS or cloud authorization.
  }
  if(!synced || (idle && !resuming))startClock();
  // A deferred STOP requires a verified clock, just like foreground HTTPS.
  if(!idle || resuming)waitForClock();
  Serial.printf("DL INIT warm=%d time=%d ready_ms=%u\n",warm,int(synced.load()),millis());
  return synced && time(nullptr)>1767225600;
}

static uint32_t seal(const NextBoot& v){
  return 0xD217AC4Bu ^ (uint32_t(v.ticket)<<16) ^ (v.mode<<8) ^ v.result;
}
static void noteAttempt(Work mode,CallEnd cause){
  if(mode==Call || mode==Transport || mode==Simulation)
    notePreflight(mode==Call?1:mode==Transport?2:3,cause);
}
static CallEnd notReady(){
  return WiFi.status()==WL_CONNECTED?CallEnd::Clock:CallEnd::Wifi;
}
static bool serviceReady(){
  return WiFi.status()==WL_CONNECTED && synced && time(nullptr)>baseline;
}
static void restartFor(Work mode,uint16_t ticket=0,uint8_t result=0){
  noteAttempt(mode,CallEnd::Pending);
  if(dotLinked())releaseDot();
  queueItem={0,ticket,uint8_t(mode),result};
  queueItem.check=seal(queueItem);
  Serial.flush();delay(100);
  if(mode!=Idle && mode!=ResumeStop && usbCancelled()){
    noteAttempt(mode,CallEnd::Cancel);
    queueItem={0,ticket,Idle,2};
    queueItem.check=seal(queueItem);
  }
  ESP.restart();
}
static uint16_t finished=0;
static uint8_t outcome=0;
static bool menuReady=false, localReady=false, primed=false, retryCleanup=false;
static uint32_t nextPoll=0,nextNet=0;
// The speaker clock is independent. NTP is used only for TLS and expiry.
void showStatusPage(){nextPoll=0;}

// Keep the associated station. Return the menu's Bluedroid pools and BLE
// memory to the heap before allocating TLS. Only one owner of BT at a time.
// Before any network operation the only durable outcome is an idle boot.
static void runFromMenu(Work mode,uint16_t ticket){
  if(mode!=Simulation && (mode!=Call || !ticket))return;
  const uint32_t origin=millis();
  noteAttempt(mode,CallEnd::Pending);
  queueItem={0,ticket,Idle,2};
  queueItem.check=seal(queueItem);
  const uint32_t idleBytes=heap_caps_get_free_size(MALLOC_CAP_8BIT);
  if(!menuReady || pendingHangup() ||
     !releaseMenuAudio() || !releaseMenuBluetooth()){
    Serial.println("DL HANDOFF cold=1 reason=state");
    restartFor(mode,ticket);
    return;
  }
  menuReady=localReady=false;
  WiFi.setAutoReconnect(false);
  // Preserve the existing cancellation window, overlapping radio teardown.
  while(millis()-origin<100)delay(5);
  const uint32_t bytes=heap_caps_get_free_size(MALLOC_CAP_8BIT);
  const uint32_t block=heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  Serial.printf("DL HANDOFF idle=%u bytes=%u block=%u ms=%u\n",idleBytes,bytes,block,millis()-origin);
  if(usbCancelled() || digitalRead(0)==LOW){
    noteAttempt(mode,CallEnd::Cancel);
    restartFor(Idle,ticket,2);
    return;
  }
  // A fragmented heap takes the proven boot path. Never try a second
  // path once the first profile request or media operation has begun.
  if(bytes<126000 || block<65536 || WiFi.status()!=WL_CONNECTED ||
     (mode==Call && !serviceReady())){
    Serial.println("DL HANDOFF cold=1 reason=resources");
    restartFor(mode,ticket);
    return;
  }
  if(mode==Simulation){
    const bool ok=localPair(true);
    Serial.printf("DL LOCAL passed=%d\n",ok);
    restartFor(Idle);
    return;
  }
  // A long idle session can outlive the 30-minute clock guarantee. Use
  // the existing bounded NTP path on demand without reassociating Wi-Fi.
  if(!recentClock()){
    synced=false;
    triesNtp=0;
    startClock();
    waitForClock();
  }
  bool ok=false;
  if(usbCancelled() || digitalRead(0)==LOW)noteAttempt(Call,CallEnd::Cancel);
  else if(!serviceReady())noteAttempt(Call,notReady());
  else if(requestWait() || pendingHangup())noteAttempt(Call,CallEnd::Cleanup);
  else ok=dialFromMenu(false,origin);
  restartFor(Idle,ticket,ok?1:2);
}

// Reuse a short burst of BLE exchanges. Leave regular idle windows for
// the Divoom app, and always disconnect before a local test or reboot.
struct LinkStats {
  uint32_t ok=0,bad=0,since=0,fresh=0,reused=0,setupMs=0,queryMs=0;
  uint8_t view=255,idle=0;
  void report(){
    Serial.printf("DL MENU view=%u linked=%u ok=%u fail=%u age_ms=%u new=%u reused=%u new_ms=%u reuse_ms=%u free=%u floor=%u\n",
       view,unsigned(dotLinked()),ok,bad,ok?millis()-since:~0u,fresh,reused,
       fresh?setupMs/fresh:0,reused?queryMs/reused:0,ESP.getFreeHeap(),ESP.getMinFreeHeap());
  }
} linkStats;
static void menuStep(){
  if(!menuReady || int32_t(millis()-nextPoll)<0)return;
  bool online=serviceReady();
  // Ditoo renders only bit 0 as blue. Show it when TLS time is ready too.
  uint8_t view=0,net=online?3:0;
  uint16_t id=0;
  auto &ls=linkStats;
  const bool reused=dotLinked();
  const uint32_t t=millis();
  if(!pollDot(net,finished,outcome,view,id,true)){
    ++ls.bad;ls.idle=0;
    nextPoll=millis()+1000;
    return;
  }
  ls.view=view;ls.since=millis();++ls.ok;
  if(reused){++ls.reused;ls.queryMs+=ls.since-t;}
  else {++ls.fresh;ls.setupMs+=ls.since-t;ls.idle=0;}
  if(view)ls.idle=0;
  if(!view && ++ls.idle>=12){
    releaseDot();ls.idle=0;
    nextPoll=millis()+1400;
  } else nextPoll=millis()+(view?200:700);
  static uint32_t last=~0u;
  uint32_t current=(uint32_t(id)<<16)|view;
  if(last!=current)Serial.printf("DL MENU view=%u id=%u net=%u last=%u result=%u\n",view,id,net,finished,outcome);
  last=current;
  if(view<4 || view==6) {
    primed=true;
    if(id!=finished){finished=0;outcome=0;}
    return;
  }
  if(!id || id==finished || (view!=9 && view!=7 && view!=4))return;
  finished=id;outcome=2;
  if(view==9){
    if(!primed || !online || !serviceReady()){
      noteAttempt(Call,!primed?CallEnd::Unconfirmed:notReady());
      Serial.println("DL FAIL menu_not_ready");return;
    }
    primed=false;
    const uint32_t wait=requestWait();
    if(wait){
      noteAttempt(Call,pendingHangup()?CallEnd::Cleanup:CallEnd::Setup);
      Serial.printf("DL LIMIT wait_s=%u auto_stop=%u\n",unsigned(wait),unsigned(automaticHangup()));
      return;
    }
    // Confirmation from the same open view, with the original ticket.
    delay(280);
    uint8_t confirm=0;
    uint16_t tag=0;
    if(pollDot(net,id,3,confirm,tag) && tag==id && (confirm==9 || confirm==10) && serviceReady()){
      Serial.printf("DL ARM lever id=%u\n",id);
      runFromMenu(Call,id);
      return;
    }
    noteAttempt(Call,serviceReady()?CallEnd::Unconfirmed:notReady());
    Serial.println("DL USER_STOP before_connect");
  } else if(localReady){
    releaseDot();
    delay(1500);
    if(view==4) outcome=playCheck()?1:2;
    else {
      audioCheck(false);
      while(audioBusy()){audioStep();delay(12);}
      outcome=audioVerified()?1:2;
    }
    Serial.printf("DL MENU test=%u result=%u\n",id,outcome);
  }
  nextPoll=millis()+400;
}

void setup(){
  esp_log_level_set("*",ESP_LOG_NONE);
  Serial.begin(115200);
  Serial.setDebugOutput(false);
  loadPairedSpeaker();
  NextBoot work=queueItem;
  queueItem={};
  if(work.check!=seal(work) || work.mode>ResumeStop ||
     (esp_reset_reason()!=ESP_RST_SW && !(work.mode==Idle && work.result==2 && esp_reset_reason()==ESP_RST_PANIC)))
    work={};
  if(work.mode==Call && !work.ticket) work={};
  // This internal boot is only for a previous hangup. It can never dial.
  const bool resuming=work.mode==ResumeStop;
  if(resuming)work.mode=Idle;
  if(work.mode!=Idle)btMemRelease(BT_MODE_BLE);
  // The UART settling delay belongs to interactive boots. A lever call
  // and its local simulation can start associating immediately.
  if(work.mode!=Call && work.mode!=Simulation)delay(150);
  Serial.printf("DL BOOT v=43 mode=%u\n",work.mode);
  pinMode(0,INPUT_PULLUP);
  const bool bench=work.mode==Loopback || work.mode==Simulation || work.mode==Local;
  ready=joinNetwork(work.mode==Idle,bench,resuming);
  if(work.mode==Loopback || work.mode==Simulation) {
    // Isolated bench operation. No account lookup, HTTPS or headset.
    if(!ready)noteAttempt(Work(work.mode),notReady());
    bool passed=ready && localPair(work.mode==Simulation);
    Serial.printf("DL LOCAL passed=%d\n",passed);
    restartFor(Idle);
  }
  bool clean=ready && (bench || (!requestWait() && recoverVoice(work.mode==Call)));
  if(work.mode!=Idle) {
    // Default to a failed ticket even if a watchdog interrupts this call.
    queueItem={0,work.ticket,Idle,2};
    queueItem.check=seal(queueItem);
    bool ok=false;
    if(clean){
      switch(work.mode) {
        case Call: ok=dialFromMenu(); break;
        case Transport: ok=dialFromMenu(true);break;
        case Local: checkRtc();break;
        case Profile: checkRtc(true);break;
        case Login: runSession(false);break;
        case Negotiate: runSession(true);break;
        case Public: checkPublic();break;
      }
    } else {
      noteAttempt(Work(work.mode),ready?CallEnd::Cleanup:notReady());
      Serial.println("DL FAIL offline_or_recovery");
    }
    restartFor(Idle,work.ticket,ok?1:2);
  }
  // At most one deferred cleanup reboot per return to the menu. If it
  // cannot connect, retain the STOP for a later explicit action.
  retryCleanup=!resuming && automaticHangup();
  finished=work.ticket;
  outcome=finished?work.result:0;
  if(!wifiSearch.pending)WiFi.setAutoReconnect(true);
  nextNet=millis()+30000;
  menuReady=speakerBegin();
  localReady=menuReady && audioBegin();
  Serial.printf("DL MENU idle=%u tests=%u free=%u\n",menuReady,localReady,ESP.getFreeHeap());
  Serial.println(ready?"DL READY":WiFi.status()==WL_CONNECTED?"DL INIT waiting_time":"DL OFFLINE");
}
static bool idleWifi(){
  if(WiFi.status()==WL_CONNECTED){
    if(wifiSearch.pending){
      wifiSearch.accept();
      WiFi.setAutoReconnect(true);
      // A manual rotation has finished. Refresh SNTP even when its old
      // server list was exhausted, and keep the original TLS clock gate.
      synced=synced.load() && recentClock();
      triesNtp=0;
      startClock();
      Serial.printf("DL INIT resumed_ms=%u\n",millis());
    }
    // Let the driver's normal reconnect handle a transient loss first.
    nextNet=millis()+5000;
    return true;
  }
  if(wifiSearch.pending){
    if(!wifiSearch.expired())return false;
    wifiSearch.drop();
  }else{
    if(int32_t(millis()-nextNet)<0)return false;
    wifiSearch.begin(wifiSearch.cached(),false);
  }
  if(!wifiSearch.next())nextNet=millis()+30000;
  return false;
}
// Assemble only complete commands. A split UART line must not block
// the menu. Reject the entire overlong line, including any valid suffix.
static bool commandReady(char (&cmd)[15]){
  static uint8_t used=0;
  static bool invalid=false;
  for(unsigned budget=32;budget && Serial.available();--budget){
    int c=Serial.read();
    if(c<0)break;
    if(c=='\r' || c=='\n'){
      bool valid=used && !invalid;
      cmd[used]=0;used=0;invalid=false;
      if(valid)return true;
      wipeRam(cmd,sizeof(cmd));
    }else if(c<32 || c>126 || used==sizeof(cmd)-1)invalid=true;
    else if(!invalid)cmd[used++]=char(c);
  }
  return false;
}
void loop(){
  const bool before=ready;
  bool stationUp=idleWifi();
  if(stationUp && !synced && triesNtp<3 && (!triesNtp || int32_t(millis()-nextNtp)>=0))startClock();
  ready=stationUp && synced && time(nullptr)>baseline;
  if(retryCleanup && ready && !requestWait())restartFor(ResumeStop,finished,outcome);
  if(before!=ready)Serial.println(ready?"DL READY":"DL OFFLINE");
  static char cmd[15]={};
  if(commandReady(cmd)) {
    if(!strcmp(cmd,"STATUS"))Serial.println(ready?"DL READY":"DL OFFLINE");
    else if(!strcmp(cmd,"BTADDR"))printBridgeAddress();
    else if(!strcmp(cmd,"INFO")){
      Serial.printf("DL INIT wifi=%u time=%u starts=%u uptime_ms=%u\n",
          unsigned(stationUp),unsigned(synced.load()),triesNtp,millis());
      printCallStats();linkStats.report();
    }
    else if(!strcmp(cmd,"ACCOUNT") && ready)restartFor(Login);
    else if(!strcmp(cmd,"NEGOTIATE") && ready)restartFor(Negotiate);
    else if(!strcmp(cmd,"DRY") && stationUp)restartFor(Local);
    else if(!strcmp(cmd,"PROFILE") && ready)restartFor(Profile);
    else if(!strcmp(cmd,"SIM") && stationUp)runFromMenu(Simulation,0);
    else if(!strcmp(cmd,"LOOP") && stationUp)restartFor(Loopback);
    else if(!strcmp(cmd,"NET") && ready)restartFor(Transport);
    else if(!strcmp(cmd,"PUBLIC") && ready)restartFor(Public);
    wipeRam(cmd,sizeof(cmd));
  }
  menuStep();
  delay(15);
}
