#include "exchange.h"
#ifdef DITOO_RTC
#include <WiFi.h>
#include <mbedtls/base64.h>
#include "talk.h"
#include <esp32-hal-alloc-bt-classic-mem.h>
#include <esp32-hal-bt.h>
#include <esp_bt_main.h>
#include <mbedtls/sha256.h>
#include <esp_heap_caps.h>
#include <esp_rom_sys.h>
#include <esp_wifi.h>
#include <atomic>
#include "rtc/esp_peer.h"
#include "rtc/esp_peer_default.h"

// The WROOM has no PSRAM. Bound Wi-Fi memory under simultaneous SCO and RTP.
extern "C" esp_err_t __real_esp_wifi_init(const wifi_init_config_t*);
extern "C" esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t *original){
 auto cfg=*original;
 // Keep the Arduino core's own static RX count. Limit dynamic bursts only.
 cfg.dynamic_rx_buf_num=6;
 cfg.dynamic_tx_buf_num=8;
 cfg.rx_ba_win=3;
 return __real_esp_wifi_init(&cfg);
}

// esp_peer 1.5.8 sends RTP before inserting it in its optional retransmission
// queue. Use its low-memory, no packet history path for this audio-only build.
// No changes to the authenticated SRTP encoder, replay checks or receive queue.
extern "C" void* __wrap_rtp_rolling_buffer_create(const void*){return nullptr;}
static RTC_NOINIT_ATTR uint32_t startupFault[5];
namespace {
// Numeric diagnostics survive the planned software restart, not power loss.
// No call/user identifiers, strings or audio. A local run has its own slot.
struct CallStats {
 uint32_t magic,kind,stage,tx,rx,mic,rendered,signal,ms,ok;
 int create,attach,stop;
 CallEnd reason;
 uint32_t input,after,late,maxLate;
};
constexpr uint32_t statsMagic=0x5D277E32;
RTC_NOINIT_ATTR CallStats voiceStats,localStats;
void resetStats(CallStats &r,uint32_t kind){
 r={};r.kind=kind;r.stage=1;r.magic=statsMagic;
}
uint8_t expected[32];
// A second, entirely local peer exists only during the explicit LOOP test.
uint8_t localExpected[32];
bool localVerified=false;
static TaskHandle_t mirrorTask=nullptr;
bool mirror(){return mirrorTask && xTaskGetCurrentTaskHandle()==mirrorTask;}
bool pinSet=false,certOK=false;
void mem(const char *event){
 Serial.printf("DL MEM %s free=%u block=%u floor=%u stack=%u bytes=%u largest=%u\n",event,
  ESP.getFreeHeap(),ESP.getMaxAllocHeap(),ESP.getMinFreeHeap(),uxTaskGetStackHighWaterMark(nullptr),
    heap_caps_get_free_size(MALLOC_CAP_8BIT),heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}
bool pinSdp(const char* txt,uint8_t* output=expected){
 const char* p=strstr(txt,"a=fingerprint:sha-256 ");
 if(!p)return false;
 p+=strlen("a=fingerprint:sha-256 ");
 if(strlen(p)<95)return false;
 for(int i=0;i<32;++i){
   if(!isxdigit(p[0])||!isxdigit(p[1])||(i!=31 && p[2]!=':'))return false;
   char tmp[]={p[0],p[1],0};output[i]=strtoul(tmp,nullptr,16);p+=3;
 }
 pinSet=true;return true;
}
void failedAlloc(size_t n,uint32_t caps,const char*){
 if(startupFault[0]!=0xAA7D1001){
   startupFault[1]=n;startupFault[2]=heap_caps_get_free_size(MALLOC_CAP_8BIT);
   startupFault[3]=heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
   startupFault[4]=caps;startupFault[0]=0xAA7D1001;
 }
 // This callback can run on a small controller/wifi stack. Avoid formatted
 // output, nested allocation or taking the serial lock on the failure path.
}
bool startBt(){
 heap_caps_register_failed_alloc_callback(failedAlloc);
 if(!heap_caps_check_integrity_all(false)){Serial.println("DL FAIL heap");return false;}
 if(!btStartMode(BT_MODE_CLASSIC_BT))return false;
 mem("bt");
 // The controller briefly stalls the shared radio. Let queued Wi-Fi frames
 // drain before Bluedroid starts allocating its pools on core 0.
 uint32_t started=millis(),stable=0;
 while(millis()-started<1800){
   delay(12);
   size_t avail=heap_caps_get_free_size(MALLOC_CAP_8BIT);
   if(avail<77600 || heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)<14500)stable=0;
   else if(++stable>=10 && millis()-started>=380)break;
 }
 mem("bt-drained");
 if(stable<10){Serial.println("DL LOW wait_bt");return false;}
 if(esp_bluedroid_init()!=ESP_OK)return false;
 mem("bt-init");
 if(esp_bluedroid_enable()!=ESP_OK)return false;
 mem("bluedroid");
 return true;
}
void releaseBt(){
 if(esp_bluedroid_get_status()==ESP_BLUEDROID_STATUS_ENABLED)esp_bluedroid_disable();
 if(esp_bluedroid_get_status()==ESP_BLUEDROID_STATUS_INITIALIZED)esp_bluedroid_deinit();
 if(btStarted())btStop();
}
// SIM only. Keep the four existing echo slots as the reference until the
// return trip completes. Both sides run on the same task during media.
struct LocalFrames {
 uint8_t data[4][160];
 uint32_t sent=0,echoed=0;
 uint8_t *at(uint32_t seq){return data[seq&3];}
 bool matches(uint32_t seq,bool echoSide,const uint8_t *buf,size_t size){
   const uint32_t limit=echoSide?sent:echoed;
   return size==160 && seq<limit && limit-seq<=4 && !memcmp(at(seq),buf,160);
 }
};
struct VoicePeer {
 esp_peer_handle_t peer=nullptr;
 esp_peer_default_cfg_t opts={};
 esp_peer_cfg_t cfg={};
 char *sdp=nullptr;
 bool connected=false,failed=false,pcmu=true;
 uint8_t testPayload=0;
 bool echoSide=false;
 LocalFrames *window=nullptr;
 uint32_t sentMic=0,lateTx=0,worstTx=0;
 uint32_t inputSignal=0,outputAtFirst=0;
 void snapshot(CallStats& r)const{
   r.tx=tx;r.rx=rx;r.mic=sentMic;
   r.rendered=hfpRendered();r.signal=hfpSignal();
   r.input=inputSignal;r.after=inputSignal?r.signal-outputAtFirst:0;
   r.late=lateTx;r.maxLate=worstTx;
 }
 // Same framing, silence gate and 20 ms clock in the local test and the call.
 bool sendFrame(uint8_t *bytes){
   if(window && !echoSide){
     if(tx-matched>=4){Serial.println("DL LOCAL window_full");failed=true;return false;}
     memcpy(window->at(tx),bytes,160);
   }
   esp_peer_audio_frame_t frame={};
   frame.pts=20*tx;frame.size=160;frame.data=bytes;
   if(esp_peer_send_audio(peer,&frame)!=0)return false;
   ++tx;
   if(window){
     if(echoSide)window->echoed=tx;
     else window->sent=tx;
   }
   return true;
 }
 bool sendDue(uint32_t now){
   int32_t late=int32_t(now-nextPacket);
   if(late<0)return true;
   if(late>=8)++lateTx;
   worstTx=max(worstTx,uint32_t(late));
   uint8_t bytes[160];
   int n=hfpTalking()?hfpTx(bytes,sizeof(bytes)):0;
   // G.711 mu-law magnitude without the sign bit. 0x70 decodes to
   // 120, 0x6f to 132. Count only sent, unpadded samples above 125.
   unsigned signal=0;
   for(int i=0;i<n;++i)signal+=(bytes[i]&0x7f)<0x70;
   if(n && !hfpTalking()){n=0;signal=0;}
   if(n<160)memset(bytes+n,255,160-n);
   if(!sendFrame(bytes))return false;
   if(signal && !inputSignal)outputAtFirst=hfpSignal();
   inputSignal+=signal;sentMic+=n;
   nextPacket=late>60?now+20:nextPacket+20;
   return true;
 }
 uint32_t matched=0,nextPacket=0,flight=0,worst=0;
 uint32_t rx=0,tx=0,bytes=0;
 static int onState(esp_peer_state_t st,void* opaque){
   auto& c=*(VoicePeer*)opaque;
   Serial.printf("DL RTC state=%d free=%u role=%u time=%u\n",int(st),ESP.getFreeHeap(),int(c.cfg.role),millis());
   if(st==ESP_PEER_STATE_CONNECTED) c.connected=mirror()?localVerified:certOK;
   if(st==ESP_PEER_STATE_CONNECT_FAILED || st==ESP_PEER_STATE_DISCONNECTED ||
      (c.connected && (st==ESP_PEER_STATE_CLOSED || st==ESP_PEER_STATE_REMOTE_AUDIO_TRACK_REMOVED)))
     c.failed=true;
   return 0;
 }
 static int onSdp(esp_peer_msg_t* msg,void *opaque){
   auto& c=*(VoicePeer*)opaque;
   if(msg && msg->type==ESP_PEER_MSG_TYPE_SDP && msg->data && msg->size>0 && msg->size<=6400){
     if(!c.sdp)c.sdp=strndup((const char*)msg->data,msg->size);
   }
   return c.sdp?0:-1;
 }
 static int onInfo(esp_peer_audio_stream_info_t* info,void* opaque){
   auto& c=*(VoicePeer*)opaque;
   c.pcmu=info && info->codec==ESP_PEER_AUDIO_CODEC_G711U;
   Serial.printf("DL CODEC pcmu=%d\n",c.pcmu);
   return 0;
 }
 static int onAudio(esp_peer_audio_frame_t* f,void* opaque){
   auto& c=*(VoicePeer*)opaque;
   if((mirror()?localVerified:certOK) && f && f->data && f->size>0 && c.pcmu){
    ++c.rx;c.bytes+=f->size;
    if(c.window){
      if(!c.window->matches(c.matched,c.echoSide,f->data,f->size)){
        Serial.printf("DL LOCAL mismatch echo=%u packet=%u size=%u\n",unsigned(c.echoSide),c.matched,unsigned(f->size));
        c.failed=true;
        return 0;
      }
      ++c.matched;
      if(!c.echoSide)hfpRx(f->data,160);
    }else if(c.testPayload){
      bool match=f->size==160;
      for(int i=8;match && i<160;i++)match=f->data[i]==uint8_t(c.testPayload+i);
      if(match){
        uint32_t t=0;memcpy(&t,f->data,4);
        uint32_t dt=micros()-t;
        c.flight+=dt;c.worst=max(c.worst,dt);c.matched++;
      }
    }else hfpRx(f->data,f->size);
   }
   return 0;
 }
 bool init(bool responder=false){
   pinSet=certOK=false;
   localVerified=false;
   // Service the 7.5 ms SCO cadence even when UDP is quiet.
   opts.agent_recv_timeout=1;
   opts.keep_role=responder;
   opts.ice_use_lite_mode=false;
   opts.rtp_cfg.audio_recv_jitter.cache_size=1280;
   opts.rtp_cfg.audio_recv_jitter.cache_timeout=75;
   opts.rtp_cfg.send_pool_size=1152;
   opts.rtp_cfg.send_queue_num=6;
   opts.rtp_cfg.max_resend_count=1;
   opts.max_candidates=2;
   cfg.role=responder?ESP_PEER_ROLE_CONTROLLED:ESP_PEER_ROLE_CONTROLLING;
   cfg.audio_info.codec=ESP_PEER_AUDIO_CODEC_G711U;
   cfg.audio_info.sample_rate=8000; cfg.audio_info.channel=1;
   cfg.audio_dir=ESP_PEER_MEDIA_DIR_SEND_RECV;
   cfg.video_dir=ESP_PEER_MEDIA_DIR_NONE;
   cfg.no_auto_reconnect=true;
   cfg.enable_data_channel=false;
   cfg.on_state=onState;cfg.on_msg=onSdp;
   cfg.on_audio_info=onInfo;cfg.on_audio_data=onAudio;cfg.ctx=this;
   cfg.extra_cfg=&opts;cfg.extra_size=sizeof(opts);
   mem("before_peer");
   int rc=esp_peer_open(&cfg,esp_peer_get_default_impl(),&peer);
   if(rc||!peer){Serial.printf("DL OPEN err=%d\n",rc);return false;}
   mem("peer");
   if(esp_peer_new_connection(peer)!=0)return false;
   if(responder)return true;
   uint32_t begin=millis();
   while(!sdp && !failed && millis()-begin<3600){esp_peer_main_loop(peer);delay(1);}
   mem("offer");
   if(!sdp)return false;
   Serial.printf("DL OFFER size=%u pcmu=%u ice=%u fingerprint=%u audio=%u\n",strlen(sdp),
    strstr(sdp,"PCMU")!=nullptr,strstr(sdp,"a=candidate:")!=nullptr,
    strstr(sdp,"a=fingerprint:sha-256 ")!=nullptr,strstr(sdp,"m=audio ")!=nullptr);
   return strstr(sdp,"m=audio ")&&strstr(sdp,"a=ice-pwd:")&&strstr(sdp,"a=fingerprint:sha-256 ");
 }
 void dropOffer(){
   if(sdp){wipeRam(sdp,strlen(sdp));free(sdp);sdp=nullptr;}
 }
 void end(){
   if(peer){esp_peer_disconnect(peer);esp_peer_close(peer);peer=nullptr;}
   dropOffer();pinSet=certOK=false;
 }
 ~VoicePeer(){end();}
};
}
extern "C" int ditoo_verify_peer(const unsigned char *der,size_t n){
  uint8_t hash[32];
 const bool second=mirror();
 bool &accepted=second?localVerified:certOK;
 const uint8_t *pin=second?localExpected:expected;
 accepted=false;
  if(!pinSet || !der || !n || mbedtls_sha256(der,n,hash,0))return 0;
  unsigned diff=0;for(int i=0;i<32;i++)diff|=hash[i]^pin[i];
  accepted=diff==0;Serial.printf("DL PEER verified=%d mirror=%d\n",int(accepted),int(second));
  return accepted;
}
namespace {
bool feed(VoicePeer& rx,const char* sdp){
 if(!sdp || !strstr(sdp,"a=candidate:"))return false;
 // The loopback test never sends a datagram over the physical interface.
 const char *candidate=strstr(sdp,"a=candidate:");
 const char *ip=candidate;
 for(int k=0;k<4;k++){
   ip=strchr(ip,' ');if(!ip)return false;++ip;
 }
 auto end=strchr(ip,' ');
 if(!end||end-ip>15)return false;
 SecureBlock local(strlen(sdp)+48);
 if(!local.data)return false;
 snprintf(local.data,local.capacity,"%.*s127.0.0.1%s",int(ip-sdp),sdp,end);
 sdp=local.data;
 Serial.printf("DL LOCAL host=%u lite=%u active=%u actpass=%u loop=%u\n",
    bool(strstr(sdp,"typ host")),bool(strstr(sdp,"a=ice-lite")),bool(strstr(sdp,"a=setup:active")),bool(strstr(sdp,"a=setup:actpass")),bool(strstr(strstr(sdp,"a=candidate:"),"127.0.0.1")));
 esp_peer_msg_t msg={};
 msg.type=ESP_PEER_MSG_TYPE_SDP;
 msg.data=(uint8_t*)sdp;msg.size=strlen(sdp);
 int rc=esp_peer_send_msg(rx.peer,&msg);
 Serial.printf("DL LOCAL sdp=%d size=%u passive=%u\n",rc,msg.size,bool(strstr(sdp,"a=setup:passive")));
 return rc==0;
}
struct Echo {
 VoicePeer listener;
 std::atomic<bool> stop{false},done{false};
 bool negotiating=false;
 static void run(void *arg){
    auto &local=*static_cast<Echo*>(arg);
    mirrorTask=xTaskGetCurrentTaskHandle();
    uint32_t now=millis();
    while(!local.stop && !local.listener.failed && millis()-now<(local.listener.window?63000u:18000u)){
       if(local.negotiating) {
         esp_peer_main_loop(local.listener.peer);
         if(local.listener.connected)break;
       }else if(!process(local.listener,37))break;
       delay(1);
    }
    local.done.store(true,std::memory_order_release);
    vTaskDelete(nullptr);
 }
 bool start(bool handshake){
   stop=false;done=false;negotiating=handshake;
   return xTaskCreatePinnedToCore(Echo::run,"test-peer",9216,this,2,nullptr,0)==pdPASS;
 }
 void join(){
   stop=true;
   while(!done.load(std::memory_order_acquire))delay(2);
   mirrorTask=nullptr;
 }
 // After the handshake neither side blocks on its peer. Pump both from
 // one task so the local responder adds no extra stack during HFP.
 bool echo(){
   mirrorTask=xTaskGetCurrentTaskHandle();
   bool ok=process(listener,37);
   mirrorTask=nullptr;
   return ok && !listener.failed;
 }
 static bool process(VoicePeer& p,uint8_t sample){
   esp_peer_main_loop(p.peer);
   if(p.connected && !p.nextPacket)p.nextPacket=millis();
   if(!p.connected)return true;
   if(p.failed)return false;
   if(p.window && !p.echoSide)return benchScoStep() && p.sendDue(millis());
   if(p.window){
     if(p.tx==p.matched)return true;
     uint8_t bytes[160];memcpy(bytes,p.window->at(p.tx),160);
     return p.sendFrame(bytes);
   }
   if(p.tx<120 && int32_t(millis()-p.nextPacket)>=0){
     uint8_t bytes[160];
     for(unsigned i=8;i<sizeof(bytes);++i)bytes[i]=uint8_t(sample+i);
     uint32_t stamp=micros();memcpy(bytes,&stamp,4);memcpy(bytes+4,&p.tx,4);
     if(!p.sendFrame(bytes))return false;
     p.nextPacket+=20;
   }
   return true;
 }
};
}
// Test both send and receive on the WROOM itself, with two independently
// pinned DTLS peers using 127.0.0.1. SIM loads the real AG stack but never
// calls hfpOpen(), negotiates SCO, requests a microphone or contacts the cloud.
bool localPair(bool audio){
 if(audio){
   resetStats(localStats,3);
   localStats.reason=CallEnd::Setup;
 }
 LocalFrames frames{};
 VoicePeer caller;
 Echo test;
 auto &listener=test.listener;
 caller.testPayload=37;listener.testPayload=91;
 if(audio){caller.window=listener.window=&frames;listener.echoSide=true;}
 if(!caller.init() || !listener.init(true))return false;
 if(!feed(listener,caller.sdp))return false;
 uint32_t now=millis();
 while(!listener.sdp && !listener.failed && millis()-now<2900){
   esp_peer_main_loop(listener.peer);delay(1);
 }
 if(!listener.sdp || !pinSdp(listener.sdp) || !pinSdp(caller.sdp,localExpected))return false;
 Serial.printf("DL LOCAL separate_certs=%d\n",int(memcmp(expected,localExpected,32)!=0));
 if(!feed(caller,listener.sdp))return false;
 if(audio){
   if(!test.start(true))return false;
   now=millis();
   while(!caller.failed && millis()-now<14000){
     if(test.done.load(std::memory_order_acquire) && (caller.connected || !listener.connected))break;
     esp_peer_main_loop(caller.peer);delay(1);
   }
   test.join();
   if(!caller.connected || !listener.connected || caller.failed || listener.failed ||
       !certOK || !localVerified)return false;
   caller.dropOffer();listener.dropOffer();
   delay(30);
   mem("local_paired");
   // Give both ICE agents a chance to release their candidate buffers.
   // In the live call this also runs during the HTTPS attach.
   now=millis();
   while(!caller.failed && !listener.failed && millis()-now<420){
     esp_peer_main_loop(caller.peer);
     esp_peer_main_loop(listener.peer);
     delay(1);
   }
   mem("local_settled");
   if(caller.failed || listener.failed || ESP.getFreeHeap()<90800 || !startBt() || !hfpInit()){
     Serial.println("DL LOCAL driver_failed");
     if(btStarted()){hfpClose();releaseBt();}
     return false;
   }
   mem("local_hfp");localStats.stage=7;
 }
 if(!audio && !test.start(false))return false;
 uint32_t floor=ESP.getFreeHeap(),sampleAt=millis(),low8=~0u;
 now=millis();
 while((audio || !test.done.load(std::memory_order_acquire)) && !caller.failed && millis()-now<(audio?60000u:16000u)){
   if(int32_t(millis()-sampleAt)>=0){
     floor=min(floor,uint32_t(ESP.getFreeHeap()));sampleAt=millis()+50;
     low8=min(low8,uint32_t(heap_caps_get_free_size(MALLOC_CAP_8BIT)));
   }
   if(usbCancelled() || !Echo::process(caller,91))break;
   // The two local UDP waits share a task. Service the 7.5 ms clock
   // between waits, as the real independent SCO callback does.
   if(audio && (!test.echo() || !benchScoStep() || !caller.sendDue(millis())))break;
   if(!audio && caller.tx>=120 && int32_t(millis()-caller.nextPacket)>250)break;
   delay(1);
 }
 // Let already submitted local packets finish after the simulated lever stops.
 if(audio && !usbCancelled() && !caller.failed && !listener.failed){
   uint32_t drain=millis();
   while(caller.rx<caller.tx && millis()-drain<80 && test.echo()){
     esp_peer_main_loop(caller.peer);delay(1);
   }
 }
 if(!audio)test.join();
 bool success=!usbCancelled() && certOK && localVerified && caller.matched>=118 && listener.matched>=118;
 Serial.printf("DL LOCAL tx=%u rx=%u match=%u peer_tx=%u peer_rx=%u peer_match=%u free=%u\n",
       caller.tx,caller.rx,caller.matched,listener.tx,listener.rx,listener.matched,ESP.getFreeHeap());
 if(audio){
   Serial.printf("DL LOCAL tx_late=%u max_ms=%u mic=%u rendered=%u\n",
       caller.lateTx,caller.worstTx,caller.sentMic,hfpRendered());
   Serial.printf("DL LOCAL driver=1 min_free=%u min_byte=%u stack_main=%u\n",
       floor,low8,uxTaskGetStackHighWaterMark(nullptr));
   bool sco=benchScoFinish() && floor>=6500 && low8>=3500;
   if(caller.sentMic)localStats.stage=8;
   caller.snapshot(localStats);localStats.ms=millis()-now;
   hfpClose();releaseBt();
   mem("local_released");
   bool exact=!caller.failed && !listener.failed && caller.tx==listener.tx &&
              caller.matched==caller.tx && listener.matched==caller.tx &&
              caller.rx==caller.tx && listener.rx==caller.tx;
   Serial.printf("DL LOCAL exact=%u checked_up=%u checked_down=%u\n",unsigned(exact),listener.matched*160,caller.matched*160);
   success=success && sco && caller.tx>2200 && exact;
   success=success && localStats.input>200000 && localStats.after>200000;
   localStats.reason=usbCancelled()?CallEnd::Cancel:CallEnd::Test;
   localStats.ok=success && localStats.reason==CallEnd::Test;
   success=localStats.ok;
 }
 if(!audio && caller.matched && listener.matched)Serial.printf("DL LOCAL latency_us=%u max=%u rev=%u rev_max=%u time_ms=%u\n",
       caller.flight/caller.matched,caller.worst,listener.flight/listener.matched,listener.worst,millis()-now);
 return success;
}

namespace {bool startAudio(VoicePeer&);}
extern bool loadBoundSession(Session &s,bool needDot);
void checkRtc(bool profile){
 if(profile){
   Session s;
   if(!loadBoundSession(s,true)){Serial.println("DL DRY profile_failed");ESP.restart();}
 }
 VoicePeer c;
 bool ok=c.init();
 c.dropOffer();
 if(ok){
   ok=startAudio(c);
   delay(400);mem("with_hfp");
   hfpClose();releaseBt();
 }
 c.end();mem("after");
 Serial.printf("DL DRY ok=%d\n",ok);Serial.flush();delay(100);ESP.restart();
}

// Remember only the identity of our own open call across a watchdog reset.
// Never re-open a microphone or redial after a restart.
extern bool loadBoundSession(Session &s,bool needDot);
namespace {
constexpr uint32_t pendingTag=0x5DD20C51;
struct Hangup {
 uint32_t tag;
 char routeId[517],callId[144];
 uint8_t recover,diagnostic;
 uint32_t began,elapsed;
};
RTC_NOINIT_ATTR Hangup pendingCall;
// Only the boot that created this call may sample its elapsed time.
// Recovery, login and HTTP retries must not advance or reset the duration.
void saveElapsed(){
 if(pendingCall.tag==pendingTag)pendingCall.elapsed=millis()-pendingCall.began;
}
bool needsStop(){
 return pendingCall.tag==pendingTag && memchr(pendingCall.routeId,0,sizeof(pendingCall.routeId)) &&
     memchr(pendingCall.callId,0,sizeof(pendingCall.callId)) &&
     acceptable(pendingCall.routeId,516,true) && acceptable(pendingCall.callId,143) &&
     !strncmp(pendingCall.callId,"rtc_",4);
}
void forgetCall(){wipeRam(&pendingCall,sizeof(pendingCall));}
// Arm once per known call, after the ID is valid. Consume the recovery
// grant before any HTTPS, even an access-token refresh or a watchdog reset.
enum class StopMode { Finish, Background, Lever };
bool rememberCall(const Session& s,const char *id,uint32_t began,bool diagnostic=false){
 if(pendingCall.tag==pendingTag)return false;
 forgetCall();
 strlcpy(pendingCall.routeId,s.dot,sizeof(pendingCall.routeId));
 strlcpy(pendingCall.callId,id,sizeof(pendingCall.callId));
 pendingCall.began=began;
 pendingCall.diagnostic=diagnostic;
 pendingCall.recover=1;
 pendingCall.tag=pendingTag;
 return true;
}
bool retryableStop(int rc){
 return rc==-5 || rc==-4 || rc==408 || rc==429 || rc==500 || rc==502 || rc==503 || rc==504;
}
// Keep the request path and response off the stack while login or token
// renewal is running. No heap-backed replacement or smaller limits.
__attribute__((noinline)) bool sendStop(Session &s,StopMode mode){
 static constexpr char format[]="/backend-api/tbo/%s/voice/calls/%s/stop";
 char path[sizeof(format)+sizeof(pendingCall.routeId)+sizeof(pendingCall.callId)];
 int length=snprintf(path,sizeof(path),format,pendingCall.routeId,pendingCall.callId);
 if(length<0 || size_t(length)>=sizeof(path))return false;
 char body[76];snprintf(body,sizeof(body),"{\"client_duration_ms\":%u}",pendingCall.elapsed);
 Exchange response(0);
 int rc=response.request(path,body,&s);
 wipeRam(path,sizeof(path));
 if(!pendingCall.diagnostic && voiceStats.magic==statsMagic && voiceStats.stage>=3)voiceStats.stop=rc;
 Serial.printf("DL STOP http=%d\n",rc);
 if((rc>=200 && rc<300)||rc==404||rc==410){forgetCall();return true;}
 const bool temporary=retryableStop(rc);
 deferRequests(temporary?15:60);
 if(temporary && mode==StopMode::Finish)pendingCall.recover=1;
 Serial.println("DL CHECK_APP");
 return false;
}
bool stopOwnCall(StopMode mode=StopMode::Finish,Session *active=nullptr){
 if(!needsStop()){
    if(pendingCall.tag==pendingTag){Serial.println("DL CHECK_APP invalid_stop");return false;}
    return true;
 }
 if(mode==StopMode::Background && pendingCall.recover!=1)return false;
 if(WiFi.status()!=WL_CONNECTED || requestWait()){Serial.println("DL STOP deferred");return false;}
 pendingCall.recover=0;
 if(active)return sendStop(*active,mode);
 Session s;
 if(!loadBoundSession(s,false))return false;
 return sendStop(s,mode);
}
// A work boot can run only one call. Once cancelled, no later gate can
// re-open it, even when the wait loop consumed the only USB byte.
CallEnd interruption=CallEnd::Pending;
bool doorClosed(){
 if(interruption!=CallEnd::Pending)return true;
 if(digitalRead(0)==LOW || usbCancelled())interruption=CallEnd::Cancel;
 else if(WiFi.status()!=WL_CONNECTED)interruption=CallEnd::Wifi;
 return interruption!=CallEnd::Pending;
}
void findMedia(cJSON *v,Exchange &response,SecureBlock &out,unsigned depth=0){
 if(!v || depth>14)return;
 if(cJSON_IsString(v)){
   const char *txt=v->valuestring;
   if(!txt)return;
   size_t n=strlen(txt);
   if(!strncmp(txt,"v=0",3) && n<out.capacity)strlcpy(out.data,txt,out.capacity);
   else if(!strncmp(txt,"dj0w",4)) {
     size_t len=0;
     if(!mbedtls_base64_decode((unsigned char*)out.data,out.capacity-1,&len,
                              (const unsigned char*)txt,n))out.data[len]=0;
   } else response.noteCall(txt);
 }
 for(auto *child=v->child;child;child=child->next)findMedia(child,response,out,depth+1);
}
__attribute__((noinline)) bool requestVoice(VoicePeer& c,Session& s,SecureBlock &answer){
 if(!c.sdp||!answer.data||doorClosed())return false;
 SecureBlock body(strlen(c.sdp)*2+100);
 if(!body.data)return false;
 {
   auto obj=Document(cJSON_CreateObject(),cJSON_Delete);
   if(!obj||!cJSON_AddStringToObject(obj.get(),"sdp",c.sdp)||
       !cJSON_AddBoolToObject(obj.get(),"instant_connect",true)||
       !cJSON_PrintPreallocated(obj.get(),body.data,body.capacity,false))return false;
 }
 c.dropOffer();
 static constexpr char format[]="/backend-api/tbo/%s/voice/calls";
 char path[sizeof(format)+sizeof(s.dot)];
 int length=snprintf(path,sizeof(path),format,s.dot);
 if(length<0 || size_t(length)>=sizeof(path))return false;
 {
   Exchange response(11264);
   mem("before_create");
   if(!response.response.data || ESP.getFreeHeap()<58000){Serial.println("DL LOW BEFORE_CREATE");return false;}
   if(doorClosed())return false;
   voiceStats.stage=3;
   const int rc=response.request(path,body.data,&s);
   body.clear();
   voiceStats.create=rc;
   Serial.printf("DL CREATE http=%d\n",rc);
   if(rc>=300 && rc<500)return false;
   auto root=response.json();
   if(root)findMedia(root.get(),response,answer);
   else if(!response.overflow && response.len){
     // The voice endpoint also returns application/sdp with a Location header.
     cJSON raw{};
     raw.type=cJSON_String;
     raw.valuestring=response.response.data;
     findMedia(&raw,response,answer);
   }
   Serial.printf("DL SDP json=%u body=%u parsed=%u\n",unsigned(bool(root)),unsigned(response.len),unsigned(strlen(answer.data)));
   if(!acceptable(response.call,143) || strncmp(response.call,"rtc_",4)){
     Serial.println("DL CHECK_APP");return false;
   }
   if(!rememberCall(s,response.call,millis()))return false;
   if(rc<200 || rc>=300)return false;
 }
 const char *audio=strstr(answer.data,"\nm=audio ");
 bool secure=audio && strncmp(audio+9,"0 ",2) && !strstr(answer.data,"\na=inactive") &&
        strstr(answer.data,"a=ice-ufrag:") && strstr(answer.data,"a=ice-pwd:") && pinSdp(answer.data);
 Serial.printf("DL ANSWER tls=%d size=%u candidates=%d\n",secure,strlen(answer.data),bool(strstr(answer.data,"a=candidate:")));
 if(!secure || doorClosed())return false;
 Serial.printf("DL SDP lite=%d udp=%d passive=%d sendrecv=%d pcmu=%d\n",
     bool(strstr(answer.data,"a=ice-lite")),bool(strstr(answer.data," udp ")||strstr(answer.data," UDP ")),
     bool(strstr(answer.data,"a=setup:passive")),bool(strstr(answer.data,"a=sendrecv")),
     bool(strstr(answer.data,"PCMU")||strstr(answer.data,"SAVPF 0")));
 return true;
}
__attribute__((noinline)) bool attachVoice(VoicePeer &c,Session &s){
 // Install the answer and exchange ICE/DTLS before asking the service to attach.
 static constexpr char format[]="/backend-api/tbo/%s/voice/calls/%s/attach";
 char path[sizeof(format)+sizeof(s.dot)+sizeof(pendingCall.callId)];
 int length=snprintf(path,sizeof(path),format,s.dot,pendingCall.callId);
 if(length<0 || size_t(length)>=sizeof(path))return false;
 Exchange link(0);
 // The server can already send RTP. Drain it during the synchronous HTTPS
 // request, otherwise UDP occupies the same RX buffers needed by TCP.
 static std::atomic<int> pumping{0};
 pumping=1;
 auto pump=[](void *opaque){
   auto& c=*static_cast<VoicePeer*>(opaque);
   const uint32_t start=millis();
   while(pumping.load(std::memory_order_acquire)==1 && !c.failed){
     if(millis()-start>=30000){c.failed=true;break;}
     esp_peer_main_loop(c.peer);delay(1);
   }
   pumping.store(0,std::memory_order_release);
   vTaskDelete(nullptr);
 };
 if(xTaskCreatePinnedToCore(pump,"dot-udp",5120,&c,2,nullptr,1)!=pdPASS)return false;
 voiceStats.stage=5;
 int attached=link.request(path,"",&s);
 voiceStats.attach=attached;
 int running=1;
 pumping.compare_exchange_strong(running,2);
 const uint32_t joinStart=millis();
 while(pumping.load(std::memory_order_acquire)){
   // The task still owns c. Never free it under a stalled callback.
   // The next boot is already Idle, with at most one close of this ID.
   if(millis()-joinStart>=5000){saveElapsed();Serial.println("DL FAIL udp_join");ESP.restart();}
   delay(2);
 }
 delay(20);
 Serial.printf("DL ATTACH http=%d\n",attached);
 return attached>=200&&attached<300&&!c.failed;
}

// Keep login, SDP, attach and the media loop in separate stack frames.
// On Xtensa inlining used to retain the setup frame even during hangup.
__attribute__((noinline)) bool establish(VoicePeer &c){
 Session s;
 {
   if(doorClosed()||!loadBoundSession(s,true)||doorClosed())return false;
   voiceStats.stage=2;
   if(!c.init()||doorClosed())return false;
   // Allocate after account lookup and local peer setup, before creating a call.
   SecureBlock answer(2600);
   if(!requestVoice(c,s,answer))return false;
   if(doorClosed())return false;
   esp_peer_msg_t msg={};
   msg.type=ESP_PEER_MSG_TYPE_SDP;msg.data=(uint8_t*)answer.data;msg.size=strlen(answer.data);
   voiceStats.stage=4;mem("before_ice");
   int rc=esp_peer_send_msg(c.peer,&msg);
   if(rc!=0){Serial.printf("DL SDP error=%d\n",rc);return false;}
   uint32_t start=millis();
   while(!c.connected && !c.failed && millis()-start<14000 && !doorClosed()){
     esp_peer_main_loop(c.peer);delay(1);
   }
   mem("media");
   if(!certOK || !c.connected || !c.pcmu || c.failed || doorClosed())return false;
 }
 return !doorClosed() && attachVoice(c,s);
}
// Service the already-open UDP socket during Bluetooth startup. Wi-Fi
// otherwise fills the socket receive queue while Bluedroid allocates its pools.
bool startAudio(VoicePeer &c){
 static std::atomic<int> state{0};
 state=0;
 auto init=[](void*) {
   const bool ok=startBt() && hfpInit();
   state.store(ok?1:-1,std::memory_order_release);
   vTaskDelete(nullptr);
 };
 if(xTaskCreatePinnedToCore(init,"dot-bt",4096,nullptr,3,nullptr,1)!=pdPASS)return false;
 const uint32_t btStart=millis();
 while(!state.load(std::memory_order_acquire)){
    if(millis()-btStart>=30000){
       if(c.connected && pendingHangup())saveElapsed();
       Serial.println("DL FAIL bt_task");ESP.restart();
    }
    if(!c.failed)esp_peer_main_loop(c.peer);
    delay(1);
 }
 delay(10);
 return state==1 && !c.failed;
}
bool speak(VoicePeer &c){
 voiceStats.stage=6;mem("before_voice");
 if(ESP.getFreeHeap()<90800){Serial.println("DL LOW BLUETOOTH");return false;}
 if(!startAudio(c))return false;
 voiceStats.stage=7;mem("audio_ready");
 if(ESP.getFreeHeap()<10500 || doorClosed() || !hfpOpen())return false;
 c.nextPacket=millis();
 uint32_t liveStart=0,stats=c.nextPacket;
 uint32_t previousRx=c.rx,lastInbound=c.nextPacket;
 CallEnd reason=CallEnd::Peer;
 while(!doorClosed() && !c.failed && c.connected && c.pcmu && certOK){
   CallEnd link=hfpPump();
   if(link!=CallEnd::Pending){reason=link;break;}
   esp_peer_main_loop(c.peer);
   uint32_t now=millis();
   if(hfpTalking() && !liveStart){liveStart=now;voiceStats.stage=8;}
   if(c.failed || !c.connected || !c.pcmu || !certOK || doorClosed())break;
   // No call-duration limit. Count every received audio packet, including
   // silence. A dead inbound path can otherwise keep sending the mic over
   // UDP even when the network has stopped forwarding return traffic.
   if(c.rx!=previousRx){previousRx=c.rx;lastInbound=now;}
   else if(liveStart && now-lastInbound>=120000u){reason=CallEnd::NoInbound;break;}
   if(!c.sendDue(now)){reason=CallEnd::Tx;Serial.println("DL TX failure");break;}
   if(now-stats>=4000){
     c.snapshot(voiceStats);saveElapsed();
     Serial.printf("DL FLOW tx=%u rx=%u mic=%u free=%u\n",c.tx,c.rx,c.sentMic,ESP.getFreeHeap());stats=now;
   }
   delay(1);
 }
 // Cut the media path before diagnostics and the HTTP hangup.
 hfpMute();
 if(interruption!=CallEnd::Pending)reason=interruption;
 if(reason==CallEnd::Lever && !liveStart)reason=CallEnd::Cancel;
 voiceStats.reason=reason;
 voiceStats.ms=liveStart?millis()-liveStart:0;
 Serial.printf("DL MEDIA tx=%u rx=%u bytes=%u mic=%u rendered=%u tx_late=%u max_ms=%u\n",
     c.tx,c.rx,c.bytes,c.sentMic,hfpRendered(),c.lateTx,c.worstTx);
 // An error must never become success because enough audio flowed
 // before the failure. Input and output activity do not prove recognition.
 if(reason!=CallEnd::Lever)return false;
 if(!liveStart || c.sentMic<3200 || hfpRendered()<800 || !c.inputSignal || !hfpSignal()){
   voiceStats.reason=CallEnd::NoSignal;return false;
 }
 return true;
}
}
// Stage zero means the new request did not reach account lookup.
void notePreflight(unsigned kind,CallEnd reason){
 CallStats& r=kind==3?localStats:voiceStats;
 resetStats(r,kind);
 r.stage=0;r.reason=reason;
}
void printCallStats(){
 auto show=[](const CallStats& r){
   if(r.magic!=statsMagic || r.kind<1 || r.kind>3 || r.stage>8)return;
   Serial.printf("DL LAST kind=%u stage=%u create=%d attach=%d stop=%d tx=%u rx=%u mic=%u rendered=%u signal=%u ms=%u ok=%u\n",
       r.kind,r.stage,r.create,r.attach,r.stop,r.tx,r.rx,r.mic,r.rendered,r.signal,r.ms,r.ok);
   Serial.printf("DL PATH kind=%u end=%u input=%u after=%u late=%u max_ms=%u\n",
       r.kind,unsigned(r.reason),r.input,r.after,r.late,r.maxLate);
 };
 show(voiceStats);show(localStats);
 if(requestWait() || pendingHangup())Serial.printf("DL LIMIT wait_s=%u auto_stop=%u\n",unsigned(requestWait()),unsigned(automaticHangup()));
 Serial.printf("DL CLEANUP pending=%u\n",unsigned(pendingCall.tag==pendingTag));
}
bool pendingHangup(){return pendingCall.tag==pendingTag;}
bool automaticHangup(){return pendingHangup() && pendingCall.recover==1 && needsStop();}
bool finishSilentCall(Session &s,const char *id,uint32_t started){
 if(!rememberCall(s,id,started,true))return false;
 saveElapsed();
 return stopOwnCall(StopMode::Finish,&s);
}
bool recoverVoice(bool lever){

 if(startupFault[0]==0xAA7D1001)
    Serial.printf("DL LOW failed=%u bytes=%u largest=%u caps=%x\n",startupFault[1],startupFault[2],startupFault[3],startupFault[4]);
 startupFault[0]=0;
 if(pendingCall.tag==pendingTag){
   if(!lever && !automaticHangup())return false;
   Serial.println("DL RECOVER");
   return stopOwnCall(lever?StopMode::Lever:StopMode::Background);
 }
 return true;
}
bool dialFromMenu(bool silent){
 if(pendingCall.tag==pendingTag)return false;
 resetStats(voiceStats,silent?2:1);
 Serial.println(silent?"DL START silent":"DL START lever");
 VoicePeer c;
 bool secure=establish(c);
 bool exchange=false;
 if(!doorClosed() && secure){
    // Drain queued RTP and release the network packet buffers used during
    // the HTTPS attach before HFP allocates Bluetooth controller memory.
    mem("attached");
    uint32_t drain=millis();
    while(!c.failed && c.connected && millis()-drain<420 && !doorClosed()){
      esp_peer_main_loop(c.peer);delay(1);
    }
    Serial.printf("DL RTC ready=%d rx=%u bytes=%u\n",!c.failed && c.connected,c.rx,c.bytes);
    if(c.failed || !c.connected || doorClosed())secure=false;
    else if(silent){
      // Check transport and available memory only. Do not connect a headset.
      mem("silent");
      if(ESP.getFreeHeap()>=90800) {bool ok=startAudio(c);mem(ok?"audio_ready":"init_failed");}
    }else exchange=speak(c);
 }
 if(interruption!=CallEnd::Pending)voiceStats.reason=interruption;
 else if(voiceStats.reason==CallEnd::Pending)
   voiceStats.reason=(silent && secure)?CallEnd::Probe:CallEnd::Setup;
 saveElapsed();c.snapshot(voiceStats);
 if(btStarted()){hfpClose();releaseBt();}
 c.end();mem("hangup");
 bool ended=stopOwnCall();
 Serial.printf("DL FINISH secure=%d exchanged=%d ended=%d\n",secure,exchange,ended);
 voiceStats.ok=secure && interruption==CallEnd::Pending && (silent||exchange) && ended;
 return voiceStats.ok;
}

#endif
