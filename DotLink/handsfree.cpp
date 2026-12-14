#include "paired.h"
// Ditoo Pro Hardware24 with the paired ESP32. Audio is held only in short
// directional FIFOs between SCO (signed 8 kHz) and authenticated PCMU.
#include "exchange.h"
#ifdef DITOO_RTC
#include <esp32-hal-alloc-bt-classic-mem.h>
#include <esp_gap_bt_api.h>
#include <esp_hf_ag_api.h>
#include <esp_timer.h>
#include <esp_attr.h>
#include <atomic>
#include "talk.h"
extern "C" uint8_t btc_conf_hf_force_wbs;
namespace {
auto &peer = pairedAddress;
std::atomic<bool> enabled{false},wanted{false},stopRequest{false},hadLink{false},hadStream{false};
std::atomic<int> slc{0},audio{0};
std::atomic<uint32_t> rate{8000},linkedAt{0};
std::atomic<bool> gotPackets{false};
uint32_t btLost=0,btBad=0,btNone=0,btDiscard=0;
std::atomic<uint32_t> aclAt{0};
std::atomic<bool> nameReady{false};
uint16_t activeHandle=0;
enum class Stage {Idle,Linking,Starting,Running,Closing};
std::atomic<Stage> stage{Stage::Idle};
// A failed local connection before SCO is different from a hangup. Only
// the former gets a single recovery within the same lever transaction.
std::atomic<bool> setupDrop{false};
uint32_t resumeAt=0,linkStart=0;
esp_timer_handle_t clockTick=nullptr;
uint32_t opened=0,deadline=0,progressAt=0,lastInput=0,lastOutput=0;
void sampleTick(void*){if(enabled)esp_hf_ag_outgoing_data_ready();}
bool isDitoo(const uint8_t *addr){return !memcmp(addr,peer,sizeof(peer));}
bool requested(){return wanted;}
void audioStop(){enabled=false;stopRequest=true;}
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
// 8 samples/ms. Start accumulating the reply during the two local notes.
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
void gapCallback(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p) {
  switch(event) {
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:
      if(requested() && p->acl_conn_cmpl_stat.stat==ESP_BT_STATUS_SUCCESS &&
         isDitoo(p->acl_conn_cmpl_stat.bda))aclAt=millis();
      break;
    case ESP_BT_GAP_READ_REMOTE_NAME_EVT:
      if(requested() && p->read_rmt_name.stat==ESP_BT_STATUS_SUCCESS &&
         isDitoo(p->read_rmt_name.bda))nameReady=true;
      break;
    case ESP_BT_GAP_CFM_REQ_EVT:
      esp_bt_gap_ssp_confirm_reply(p->cfm_req.bda, requested() && isDitoo(p->cfm_req.bda));
      break;
    case ESP_BT_GAP_PIN_REQ_EVT: {
      esp_bt_pin_code_t pin = {'0','0','0','0'};
      bool allow = requested() && isDitoo(p->pin_req.bda) && !p->pin_req.min_16_digit;
      esp_bt_gap_pin_reply(p->pin_req.bda,allow,allow?4:0,pin);
      break;
    }
    case ESP_BT_GAP_AUTH_CMPL_EVT:
      if (isDitoo(p->auth_cmpl.bda)) Serial.printf("HFP auth=%d\n",p->auth_cmpl.stat);
      break;
    default: break;
  }
}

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
    if(played.load()>=4000 && enabled.load()){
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
 for(;i+1<bytes && n<noteEnd;i+=2,++n){
   int pos=int(n)-(n<1700?400:1900);
   if(pos>=0 && pos<990){
     int edge=min(min(pos,990-pos),160);
     int v=15*sine64[(n*(n<1700?6:8))&63]*edge/160;
     buf[i]=uint8_t(v);buf[i+1]=uint8_t(uint16_t(v)>>8);
   }
 }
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
std::atomic<bool> hfpReady{false};
bool hfpRequested=false;
void localDisconnect(){
  enabled=false;
  const Stage phase=stage.load();
  if(requested() && !hadStream && !authorized && !leverStop &&
     (phase==Stage::Linking || phase==Stage::Starting))setupDrop=true;
  else stopRequest=true;
}
void hfpCallback(esp_hf_cb_event_t event, esp_hf_cb_param_t *p) {
  switch(event) {
    case ESP_HF_PROF_STATE_EVT:
      hfpReady=p->prof_stat.state==ESP_HF_INIT_SUCCESS;
      break;
    case ESP_HF_CONNECTION_STATE_EVT: {
      auto &c=p->conn_stat;
      if (!isDitoo(c.remote_bda) || !requested()) {
        if (c.state == ESP_HF_CONNECTION_STATE_CONNECTED || c.state == ESP_HF_CONNECTION_STATE_SLC_CONNECTED)
          esp_hf_ag_slc_disconnect(c.remote_bda);
        if (!isDitoo(c.remote_bda)) break;
      }
      if (c.state==ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
        hadLink=true;
        nameReady=false;
        linkedAt=millis();
        esp_bt_gap_read_remote_name(peer);
      }
      // Publish the SLC state only after its timestamp and readiness reset.
      slc=c.state;
      Serial.printf("HFP link=%d feat=%lx\n",c.state,(unsigned long)c.peer_feat);
      if (c.state==ESP_HF_CONNECTION_STATE_DISCONNECTED)localDisconnect();
      break;
    }
    case ESP_HF_AUDIO_STATE_EVT: {
      auto &a=p->audio_stat;
      bool open=a.state==ESP_HF_AUDIO_STATE_CONNECTED || a.state==ESP_HF_AUDIO_STATE_CONNECTED_MSBC;
      if(open && isDitoo(a.remote_addr)) hadStream=true;
      if (!isDitoo(a.remote_addr) || (open && stage!=Stage::Starting)) {
        if (open) esp_hf_ag_audio_disconnect(a.remote_addr);
        break;
      }
      Serial.printf("HFP stream=%d ms=%lu frame=%u heap=%lu biggest=%lu\n",a.state,
        (unsigned long)millis(),a.preferred_frame_size,(unsigned long)ESP.getFreeHeap(),(unsigned long)ESP.getMaxAllocHeap());
      if (open) {
        rate = a.state==ESP_HF_AUDIO_STATE_CONNECTED_MSBC ? 16000 : 8000;
        activeHandle = a.sync_conn_handle;
        if (rate!=8000 || esp_hf_ag_register_data_callback(incoming,outgoing)!=ESP_OK ||
            esp_timer_start_periodic(clockTick,7500)!=ESP_OK) stopRequest=true;
        else enabled=true;
      }
      audio=a.state;
      if (a.state==ESP_HF_AUDIO_STATE_DISCONNECTED)localDisconnect();
      break;
    }
    case ESP_HF_PKT_STAT_NUMS_GET_EVT:
      if(stage==Stage::Running){
        btLost=p->pkt_nums.rx_lost;btBad=p->pkt_nums.rx_err;
        btNone=p->pkt_nums.rx_none;btDiscard=p->pkt_nums.tx_discarded;
        gotPackets.store(true,std::memory_order_release);
      }
      Serial.printf("HFP packets rx=%u correct=%u bad=%u none=%u lost=%u tx=%u discarded=%u\n",
        unsigned(p->pkt_nums.rx_total),unsigned(p->pkt_nums.rx_correct),unsigned(p->pkt_nums.rx_err),
        unsigned(p->pkt_nums.rx_none),unsigned(p->pkt_nums.rx_lost),
        unsigned(p->pkt_nums.tx_total),unsigned(p->pkt_nums.tx_discarded)); break;
    case ESP_HF_CIND_RESPONSE_EVT:
      esp_hf_ag_cind_response(p->cind_rep.remote_addr, ESP_HF_CALL_STATUS_NO_CALLS,
        ESP_HF_CALL_SETUP_STATUS_IDLE,ESP_HF_NETWORK_STATE_AVAILABLE,4,
        ESP_HF_ROAMING_STATUS_INACTIVE,5,ESP_HF_CALL_HELD_STATUS_NONE);
      break;
    case ESP_HF_IND_UPDATE_EVT:
      esp_hf_ag_ciev_report(p->ind_upd.remote_addr,ESP_HF_IND_TYPE_SERVICE,1);
      esp_hf_ag_ciev_report(p->ind_upd.remote_addr,ESP_HF_IND_TYPE_CALL,0);
      esp_hf_ag_ciev_report(p->ind_upd.remote_addr,ESP_HF_IND_TYPE_CALLSETUP,0);
      break;
    case ESP_HF_COPS_RESPONSE_EVT: {
      static char label[]="Ditoo";
      esp_hf_ag_cops_response(p->cops_rep.remote_addr,label);
      break;
    }
    case ESP_HF_CLCC_RESPONSE_EVT:
      esp_hf_ag_clcc_response(p->clcc_rep.remote_addr,0,ESP_HF_CURRENT_CALL_DIRECTION_OUTGOING,
        ESP_HF_CURRENT_CALL_STATUS_ACTIVE,ESP_HF_CURRENT_CALL_MODE_VOICE,
        ESP_HF_CURRENT_CALL_MPTY_TYPE_SINGLE,nullptr,ESP_HF_CALL_ADDR_TYPE_UNKNOWN);
      break;
    case ESP_HF_UNAT_RESPONSE_EVT: esp_hf_ag_unknown_at_send(p->unat_rep.remote_addr,nullptr); break;
    case ESP_HF_CHUP_RESPONSE_EVT:
      if(stage==Stage::Running && authorized)leverStop=true;
      audioStop();break;
    default: break;
  }
}

} // namespace
bool hfpInit() {
 btc_conf_hf_force_wbs=0;
 uint8_t io=ESP_BT_IO_CAP_NONE;
 esp_timer_create_args_t tick={};
 tick.callback=sampleTick;tick.name="dot-sco";tick.skip_unhandled_events=true;
 if(esp_timer_create(&tick,&clockTick)!=ESP_OK ||
      esp_bt_gap_register_callback(gapCallback)!=ESP_OK ||
      esp_bt_gap_set_device_name("DitooBridge")!=ESP_OK ||
      esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE,&io,sizeof(io))!=ESP_OK ||
      esp_hf_ag_register_callback(hfpCallback)!=ESP_OK ||esp_hf_ag_init()!=ESP_OK)return false;
 hfpRequested=true;
 for(unsigned i=0;!hfpReady && i<100;++i)delay(15);
 return hfpReady;
}
bool hfpOpen(){
 if(!hfpReady)return false;
 // Bound an unanswered controller page to 3.2 s. The profile may page
 // more than once. Leave the outer SLC deadline and voice timeout intact.
 if(esp_bt_gap_set_page_timeout(0x1400)!=ESP_OK)Serial.println("DL RADIO default_page");
 linkStart=millis();deadline=linkStart+14500;
 wanted=true;stage=Stage::Linking;
 return esp_hf_ag_slc_connect(peer)==ESP_OK;
}
void hfpMute(){enabled=false;}
CallEnd hfpPump(HfpTimes &times) {
 auto now=millis();
 if(stage==Stage::Linking && !times.acl)times.acl=aclAt.load();
 if(stopRequest)return leverStop?CallEnd::Lever:CallEnd::Headset;
 if(stage!=Stage::Running && int32_t(now-deadline)>=0)return CallEnd::Headset;
 if(setupDrop.load(std::memory_order_relaxed) && setupDrop.exchange(false)){
   if(hadStream || authorized || leverStop || times.retry ||
      (stage!=Stage::Linking && stage!=Stage::Starting))return CallEnd::Headset;
   if(!resumeAt)resumeAt=(now+350)|1u; // coalesce audio and control disconnects
 }
 if(resumeAt){
   if(stopRequest || !wanted || leverStop || hadStream || enabled || authorized)return CallEnd::Headset;
   if(int32_t(now-resumeAt)<0 || audio!=0)return CallEnd::Pending;
   if(slc==ESP_HF_CONNECTION_STATE_DISCONNECTED){
     // Never issue another connect while a previous link is still in flight.
     if(now-linkStart>=14500)return CallEnd::Headset;
     resumeAt=0;times.retry=1;stage=Stage::Linking;deadline=linkStart+14500;
     nameReady=false;aclAt=0;times.acl=times.slc=times.vra=0;
     Serial.println("DL RADIO retry=slc");
     esp_bt_gap_set_page_timeout(0x2000); // Full 5.12 s for the final page.
     if(stopRequest || esp_hf_ag_slc_connect(peer)!=ESP_OK)return CallEnd::Headset;
     return CallEnd::Pending;
   }
   if(slc!=ESP_HF_CONNECTION_STATE_SLC_CONNECTED)return CallEnd::Pending;
   resumeAt=0;times.retry=2;
   if(stage==Stage::Starting){
     Serial.println("DL RADIO retry=voice");
     times.vra=now;
     if(stopRequest || esp_hf_ag_vra_control(peer,ESP_HF_VR_STATE_ENABLED)!=ESP_OK)return CallEnd::Headset;
     return CallEnd::Pending;
   }
 }
 if(stage==Stage::Linking && slc==ESP_HF_CONNECTION_STATE_SLC_CONNECTED){
    // The existing name query is only a readiness hint. The paired address,
    // SLC and subsequent in-band lever confirmation remain mandatory.
    times.slc=linkedAt.load();
    // The callback can publish its timestamp just after we sampled now.
    if(int32_t(now-times.slc)<(nameReady.load()?90:851))return CallEnd::Pending;
    times.vra=now;
    stage=Stage::Starting;deadline=now+6500;
    if(esp_hf_ag_vra_control(peer,ESP_HF_VR_STATE_ENABLED)!=ESP_OK)return CallEnd::Headset;
 }else if(stage==Stage::Starting && enabled){
    times.sco=now;
    stage=Stage::Running;opened=now;Serial.println("DL ARM wait_sco");
 }else if(stage==Stage::Running && !authorized && now-opened>3400){
    Serial.println("DL FAIL no_voice_consent");return CallEnd::NoConsent;
 }else if(stage==Stage::Running && authorized && opened){
    opened=0;progressAt=now;lastInput=captured;lastOutput=played;
   Serial.println("DL SPEAK");
 }else if(stage==Stage::Running && authorized && now-progressAt>=1500){
   // Without both SCO callbacks the lever path or playback has stalled.
   uint32_t in=captured,out=played;
   if(in==lastInput || out==lastOutput){
     audioStop();Serial.println("DL FAIL sco_stall");return CallEnd::Stall;
   }
   progressAt=now;lastInput=in;lastOutput=out;
 }
 return CallEnd::Pending;
}
bool hfpTalking(){return enabled && authorized && stage==Stage::Running;}
uint32_t hfpRendered(){return rendered.load();}
uint32_t hfpSignal(){return audible.load();}
void hfpRx(const uint8_t *data,size_t n){
 if(!hfpTalking())return;
 if(played>=noteEnd-playReserve){
   const uint32_t now=millis();
   if(lastRx)gapMs=max(gapMs,now-lastRx);
   lastRx=now;
   down.putBurst(data,n);
 }
 fromDot+=n;
}
int hfpTx(uint8_t *data,size_t n){
 return up.take(data,n,480,240,sendPrimed,200);
}
void hfpClose(Playout *report){
 enabled=false;wanted=false;
 if(clockTick && esp_timer_is_active(clockTick))esp_timer_stop(clockTick);
 if(stage==Stage::Running && audio!=0){esp_hf_ag_pkt_stat_nums_get(activeHandle);delay(50);}
 stage=Stage::Closing;
 if(slc==ESP_HF_CONNECTION_STATE_SLC_CONNECTED)esp_hf_ag_vra_control(peer,ESP_HF_VR_STATE_DISABLED);
 if(audio!=0)esp_hf_ag_audio_disconnect(peer);
 for(int i=0;audio!=0&&i<70;++i)delay(15);
 if(slc!=0)esp_hf_ag_slc_disconnect(peer);
 for(int i=0;slc!=0&&i<100;++i)delay(15);
 if(hfpReady && esp_hf_ag_deinit()==ESP_OK)for(int i=0;hfpReady&&i<60;++i)delay(15);
 if(clockTick){esp_timer_delete(clockTick);clockTick=nullptr;}
 if(report){
   *report={gapMs,starves,padded,down.trimmed,down.dropped,down.peak};
   if(gotPackets.load(std::memory_order_acquire)){
     report->btStats=1;report->btLost=btLost;report->btBad=btBad;
     report->btNone=btNone;report->btDiscard=btDiscard;
   }
 }
 lastPcm=0;
 Serial.printf("DL AUDIO up_peak=%u drop=%u under=%u trim=%u down_peak=%u drop=%u under=%u trim=%u\n",
       up.peak,up.dropped,up.under,up.trimmed,down.peak,down.dropped,down.under,down.trimmed);
 up.clear();down.clear();
 if(leverStop)Serial.println("DL USER_STOP lever");
 Serial.printf("DL ARM markers=%u stop=%u active=%u\n",control.starts,control.stops,unsigned(authorized.load()));
 wipeRam(control.block,sizeof(control.block));
 Serial.printf("DL AUDIO rendered=%u signal=%u\n",hfpRendered(),audible.load());
 Serial.printf("DL AUDIO mic=%u active=%u speaker=%u return=%u\n",captured.load(),micActivity.load(),played.load(),fromDot.load());
}
// On-board bench. Load the real HFP profile for memory pressure, but keep
// the link, the SCO timer and the hardware audio callbacks disarmed.
// Each step produces one 60 sample SCO frame at the actual 8 kHz cadence.
// Exercise confirmation, two local notes, a 500 Hz voice surrogate and
// hangup using the same DSP and FIFOs as the physical call.
namespace {
struct SimulatedSco {
 uint32_t started=0,frames=0,firstReply=0,active=0,stopAt=0,stopped=0,late=0;
 uint32_t audioUs=0,over100=0,shortUs=0;
};
SimulatedSco sim;
}
bool benchScoStep(){
 if(!sim.started){
   if(!hfpReady || wanted || enabled || stage!=Stage::Idle || !clockTick ||
      esp_timer_is_active(clockTick) || audio!=0 || slc!=0 || hadStream || hadLink)return false;
   sim.started=micros();stage=Stage::Running;enabled=true;opened=millis();
 }
 uint32_t us=micros()-sim.started;
 int16_t input[60],output[60];
 while(us>=sim.frames*7500u && enabled){
   unsigned f=sim.frames++;
   bool end=f>=5984; // Press just before the 45 second safety limit.
   if(end && !sim.stopAt)sim.stopAt=us;
   if(us>f*7500u+7500u)++sim.late;
   for(unsigned j=0;j<60;j++){
     int x=(f<100 || end)?(((end?j:j/2)&2)?-6500:6500):
              (f>=280 ? 20*sine64[((f*60+j)*4)&63]:0);
     if(f<45 || (f<100 && f%11==3) || (end && f%5==1))x=0;
     input[j]=x;
   }
   uint32_t t0=micros();
   incoming((const uint8_t*)input,sizeof(input));
   outgoing((uint8_t*)output,sizeof(output));
   uint32_t dt=micros()-t0;
   // Compare the same 5,664 full-duplex frames, without control tones.
   if(f>=320 && !end){
     sim.audioUs+=dt;
     if(dt>100)++sim.over100;else sim.shortUs+=dt;
   }
   if(f>=280)for(int16_t v:output)if(abs(v)>180){
     sim.active++;if(!sim.firstReply)sim.firstReply=us;
   }
 }
 HfpTimes unused{};
 if(enabled && us<45100000 && hfpPump(unused)==CallEnd::Pending)return true;
 sim.stopped=us;
 uint32_t delayUs=sim.firstReply>=2100000?sim.firstReply-2100000:0;
 uint32_t endUs=sim.stopAt?sim.stopped-sim.stopAt:0;
 Serial.printf("DL LOCAL pcm_us=%u short_us=%u over100=%u frames=%u\n",
    sim.audioUs,sim.shortUs,sim.over100,sim.frames>320?min(5984u,unsigned(sim.frames))-320:0);
 Serial.printf("DL LOCAL sco=%u active=%u late=%u echo_us=%u end_us=%u\n",
   sim.frames,sim.active,sim.late,delayUs,endUs);
 return false;
}
bool benchScoFinish(){
 uint32_t loss=up.dropped+down.dropped+up.trimmed+down.trimmed+up.under+down.under;
 bool ok=!wanted && !hadStream && !hadLink && authorized && leverStop && captured>350000 && played>336000 &&
     fromDot>320000 && hfpRendered()>320000 && audible>200000 && loss<3400 && sim.active>200000 && sim.firstReply>2100000 &&
     sim.firstReply<2300000 && sim.stopAt && sim.stopped-sim.stopAt<120000;
 enabled=false;stage=Stage::Idle;
 Serial.printf("DL LOCAL control=%u stop=%u captured=%u played=%u echoed=%u missed=%u\n",
    unsigned(authorized.load()),unsigned(leverStop.load()),captured.load(),played.load(),fromDot.load(),loss);
 Serial.printf("DL LOCAL fifo_up=%u fifo_down=%u under_up=%u under_down=%u trim_up=%u trim_down=%u\n",
    up.peak,down.peak,up.under,down.under,up.trimmed,down.trimmed);
 up.clear();down.clear();wipeRam(control.block,sizeof(control.block));
 return ok;
}
#endif
