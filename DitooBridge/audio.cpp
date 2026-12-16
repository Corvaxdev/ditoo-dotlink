// Local, time-limited HFP audio test. The PC never receives PCM samples.
#include "bridge.h"
#include "paired.h"
#ifdef DITOO_PAIR
#include "PairVoice.h"
#endif
#include <esp32-hal-alloc-bt-classic-mem.h>
#include <esp_gap_bt_api.h>
#include <esp_hf_ag_api.h>
#include <esp_timer.h>
#include <atomic>

// ESP-IDF 5.5.5 Bluedroid AG preference (btc_hf_ag.c). The prebuilt core
// enables wideband by default. This is a one-byte, version-specific symbol.
extern "C" uint8_t btc_conf_hf_force_wbs;
#include <esp_a2dp_api.h>
#include <esp_avrc_api.h>

namespace {
auto &peer = pairedAddress;
constexpr uint32_t listenMs = 3200;
enum class Stage { Idle, Linking, Starting, Running, Draining, Closing };
std::atomic<Stage> stage{Stage::Idle};
std::atomic<int> slc{0}, audio{0};
std::atomic<bool> stopRequest{false}, enabled{false};
std::atomic<bool> hadLink{false}, hadStream{false}, cancelled{false};
std::atomic<uint32_t> rxSamples{0}, txSamples{0}, peak{0}, voiced{0}, rate{8000};
uint32_t deadline = 0, held = 0;
std::atomic<uint32_t> linkedAt{0};
std::atomic<bool> musicLink{false};
std::atomic<int> musicState{0}, musicStream{0};
std::atomic<bool> chime{false}, musicReady{false};
std::atomic<uint32_t> stereoFrames{0};
esp_timer_handle_t clockTick = nullptr;
uint16_t activeHandle=0;
bool gotStats=false, needMedia=false;
std::atomic<uint32_t> goodFrames{0}, postTonePeak{0}, postToneSamples{0};
uint32_t drainFrom=0;
// A 20 ms running quadrature detector, no audio buffers. Each result
// is an average for one phase of a two-tone acoustic test. 1250 Hz
// is the control frequency. The detector never decides MIC success.
static const int8_t sine64[64]={
  0,12,25,37,49,60,71,81,90,98,106,112,117,122,125,126,127,126,125,122,117,112,106,98,90,81,71,60,49,37,25,12,
  0,-12,-25,-37,-49,-60,-71,-81,-90,-98,-106,-112,-117,-122,-125,-126,-127,-126,-125,-122,-117,-112,-106,-98,-90,-81,-71,-60,-49,-37,-25,-12
};
struct ToneMeter {
  int32_t x[3],y[3];
  uint32_t levels[4][3], windows[4];
  void feed(int pcm,uint32_t index,uint32_t sr) {
    if (index>=sr*22/10) return;
    uint32_t phase=(index*(16000/sr))&63;
    for(unsigned b=0;b<3;b++) {
      uint32_t p=phase*(b+3);
      x[b]+=pcm*sine64[p&63];
      y[b]+=pcm*sine64[(p+16)&63];
    }
    const uint32_t len=sr/50;
    if((index+1)%len!=0) return;
    unsigned t=(index+1)/len;
    unsigned row=t<=42 ? 0 : t<=67 ? 1 : t<=92 ? 2 : 3;
    windows[row]++;
    for(unsigned b=0;b<3;b++) {
      levels[row][b]+=(uint32_t(abs(x[b]))+uint32_t(abs(y[b])))/(len*64);
      x[b]=y[b]=0;
    }
  }
  void report() const {
    for(unsigned i=0;i<4;i++) if(windows[i])
      Serial.printf("HFP levels part=%u f750=%u f1000=%u f1250=%u\n",i,
         unsigned(levels[i][0]/windows[i]),unsigned(levels[i][1]/windows[i]),unsigned(levels[i][2]/windows[i]));
  }
};
ToneMeter tones{};

void sampleTick(void*) {
  if(enabled.load()) esp_hf_ag_outgoing_data_ready();
}
bool latched = false;
std::atomic<bool> standby{false},paging{false};
unsigned retries=0;
uint32_t retryAt=0;

bool isDitoo(const uint8_t *addr) { return !memcmp(addr,peer,sizeof(peer)); }
bool requested() {
  Stage s = stage.load();
  return standby || musicLink || s == Stage::Linking || s == Stage::Starting || s == Stage::Running;
}

void gapCallback(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p) {
  switch(event) {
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

// Audio runs in the Bluetooth task. Do not retain, print or forward a recording.
void incoming(const uint8_t *pcm, uint32_t bytes) {
  if (!enabled.load()) return;
#ifdef DITOO_PAIR
  if(pairvoice::selected){pairvoice::input(pcm,bytes);return;}
#endif
  uint32_t loud=0, mx=peak.load(), tail=postTonePeak.load(), n=rxSamples.load();
  const uint32_t sr=rate.load(), afterTone=sr*21/10;
  uint32_t count=0;
  for (uint32_t i=0; i+1<bytes; i+=2) {
    int x = (int16_t)(pcm[i] | (uint16_t(pcm[i+1]) << 8));
    tones.feed(x,n+i/2,sr);
    uint32_t a = x<0 ? -x : x;
    if (a>mx) mx=a;
    if (a>80) ++loud;
    if (n+i/2>=afterTone) {
      if (a>tail) tail=a;
      if (a>80) ++count;
    }
  }
  postTonePeak=tail;
  postToneSamples+=count;
  peak = mx;
  voiced += loud;
  rxSamples += bytes / 2;
}

uint32_t outgoing(uint8_t *buf, uint32_t bytes) {
  const bool play = enabled.load();
#ifdef DITOO_PAIR
  if(play && pairvoice::selected)return pairvoice::output(buf,bytes);
#endif
  const uint32_t sr = rate.load();
  uint32_t n=txSamples.load();
  memset(buf, 0, bytes);
  for (uint32_t i=0; play && i+1<bytes; i+=2, ++n) {
    // Two brief quiet notes at -23.8 dBFS with a 25 ms ramp.
    bool second=n>=sr*13/10;
    int pos=int(n)-int(second ? sr*14/10 : sr*9/10);
    int end=int(sr*7/20);
    if (pos>=0 && pos<end) {
      int ramp = min(min(pos,end-pos),int(sr/40));
      uint32_t phase=(n*(16000/sr)*(second?4:3))&63;
      int16_t sample = 17*sine64[phase]*ramp/int(sr/40);
      buf[i] = sample & 255;
      buf[i+1] = (uint16_t)sample >> 8;
    }
  }
  txSamples=n;
  return bytes & ~1U;
}

std::atomic<bool> hfpReady{false};
bool hfpRequested=false;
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
        linkedAt=millis();
      }
      slc=c.state;
      if(c.state==ESP_HF_CONNECTION_STATE_SLC_CONNECTED || c.state==ESP_HF_CONNECTION_STATE_DISCONNECTED)paging=false;
      Serial.printf("HFP link=%d feat=%lx\n",c.state,(unsigned long)c.peer_feat);
      if (c.state==ESP_HF_CONNECTION_STATE_DISCONNECTED) { enabled=false; stopRequest=true; }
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
#ifdef DITOO_PAIR
        if(pairvoice::selected && rate!=8000){audio=a.state;stopRequest=true;break;}
#endif
        if (esp_hf_ag_register_data_callback(incoming,outgoing)!=ESP_OK ||
            esp_timer_start_periodic(clockTick,7500)!=ESP_OK) stopRequest=true;
        else enabled=true;
      }
      if (a.state==ESP_HF_AUDIO_STATE_DISCONNECTED) { enabled=false; stopRequest=true; }
      audio=a.state;
      break;
    }
    case ESP_HF_PKT_STAT_NUMS_GET_EVT:
      if(stage==Stage::Running) goodFrames=p->pkt_nums.rx_correct;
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
    case ESP_HF_CHUP_RESPONSE_EVT: audioStop(); break;
    default: break;
  }
}

// Ditoo defers HFP routing until A2DP and AVRCP both report connected.
// Use the music link for signalling only. Voice remains on the SCO path.
std::atomic<bool> tgtInit{false}, tgtLink{false};
void targetEvent(esp_avrc_tg_cb_event_t event,esp_avrc_tg_cb_param_t *p) {
  if (event==ESP_AVRC_TG_PROF_STATE_EVT)
    tgtInit=p->avrc_tg_init_stat.state==ESP_AVRC_INIT_SUCCESS;
  if (event==ESP_AVRC_TG_CONNECTION_STATE_EVT && isDitoo(p->conn_stat.remote_bda)) {
    tgtLink=p->conn_stat.connected;
    Serial.printf("A2DP AVRCP target=%d\n",int(tgtLink));
  }
}
bool openControls() {
  tgtLink=false;
  if (esp_avrc_tg_register_callback(targetEvent)!=ESP_OK || esp_avrc_tg_init()!=ESP_OK) return false;
  for(unsigned i=0;i<60 && !tgtInit;i++) delay(20);
  return tgtInit;
}
void musicEvent(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *p) {
  if (event==ESP_A2D_PROF_STATE_EVT) {
    musicReady = p->a2d_prof_stat.init_state==ESP_A2D_INIT_SUCCESS;
  } else if (event==ESP_A2D_CONNECTION_STATE_EVT) {
    if (!isDitoo(p->conn_stat.remote_bda)) {
      if (p->conn_stat.state==ESP_A2D_CONNECTION_STATE_CONNECTED)
        esp_a2d_source_disconnect(p->conn_stat.remote_bda);
      return;
    }
    musicState=p->conn_stat.state;
    Serial.printf("A2DP link=%d heap=%u\n",int(musicState),unsigned(ESP.getFreeHeap()));
  } else if (event==ESP_A2D_AUDIO_STATE_EVT && isDitoo(p->audio_stat.remote_bda)) {
    musicStream=p->audio_stat.state;
    Serial.printf("A2DP stream=%d\n",int(musicStream));
  } else if (event==ESP_A2D_MEDIA_CTRL_ACK_EVT) {
    Serial.printf("A2DP ack=%d status=%d\n",p->media_ctrl_stat.cmd,p->media_ctrl_stat.status);
    if (chime && p->media_ctrl_stat.cmd==ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
        p->media_ctrl_stat.status==ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
  }
}
int32_t stereo(uint8_t *buf, int32_t bytes) {
  if (!buf || bytes<=0) return 0;
  memset(buf,0,bytes);
  uint32_t n=stereoFrames.load();
  for(int i=0; chime && i+3<bytes; i+=4,++n) {
    int t=int(n)-33075;
    if (t<0 || t>=24255) continue;
    int ramp=min(min(t,24255-t),882);
    int16_t v=900*sinf(6.28318530718f*float(t%90)/90.0f)*ramp/882.0f;
    buf[i]=buf[i+2]=v&255;
    buf[i+1]=buf[i+3]=uint16_t(v)>>8;
  }
  stereoFrames=n;
  return bytes;
}
void closeMedia() {
  chime=false;
  if (musicStream==ESP_A2D_AUDIO_STATE_STARTED) {
    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
    delay(250);
  }
  if(musicState!=ESP_A2D_CONNECTION_STATE_DISCONNECTED) esp_a2d_source_disconnect(peer);
  for(unsigned i=0;i<100 && musicState;i++) delay(20);
  if(tgtInit) esp_avrc_tg_deinit();
  for(unsigned i=0;i<60 && tgtInit;i++) delay(20);
  if(musicReady) esp_a2d_source_deinit();
  for(unsigned i=0;i<100 && musicReady;i++) delay(20);
  musicLink=false;
}
bool openMedia(unsigned maxWaitMs=12000) {
  musicLink=true;
  musicStream=0;
  stereoFrames=0;
  // Don't inherit a late connection event from an aborted discovery.
  if(musicReady || musicState!=ESP_A2D_CONNECTION_STATE_DISCONNECTED) return false;
  if(esp_a2d_register_callback(musicEvent)!=ESP_OK || esp_a2d_source_init()!=ESP_OK ||
      esp_a2d_source_register_data_callback(stereo)!=ESP_OK) return false;
  for(unsigned i=0;i<100 && !musicReady;i++) delay(20);
  if (!musicReady || esp_a2d_source_connect(peer)!=ESP_OK) return false;
  for(unsigned i=0;i<maxWaitMs/25 && musicState!=ESP_A2D_CONNECTION_STATE_CONNECTED;i++) {
    delay(25);
    if(i>40 && musicState==ESP_A2D_CONNECTION_STATE_DISCONNECTED) break;
  }
  return musicState==ESP_A2D_CONNECTION_STATE_CONNECTED;
}

bool ready=false;
}

bool audioBegin() {
  pinMode(0,INPUT_PULLUP);
  btc_conf_hf_force_wbs=0;
  uint8_t io=ESP_BT_IO_CAP_NONE;
  esp_timer_create_args_t tick={};
  tick.callback=sampleTick;
  tick.name="ag-pcm";
  tick.skip_unhandled_events=true;
  ready = esp_timer_create(&tick,&clockTick)==ESP_OK && esp_bt_gap_register_callback(gapCallback)==ESP_OK &&
          esp_bt_gap_set_device_name("DitooBridge")==ESP_OK &&
          esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE,&io,sizeof(io))==ESP_OK;
  return ready;
}
bool audioBusy() { return musicLink || stage!=Stage::Idle; }
void copySpeakerAddress(uint8_t out[6]){memcpy(out,peer,6);}
bool menuHeadsetReady(){
 return standby && hfpReady && slc==ESP_HF_CONNECTION_STATE_SLC_CONNECTED && !audio && !enabled;
}
bool menuAudioActive(){return audio!=0 || enabled;}
static bool ensureProfile(){
 if(!hfpRequested)
   hfpRequested=esp_hf_ag_register_callback(hfpCallback)==ESP_OK && esp_hf_ag_init()==ESP_OK;
 return hfpRequested;
}
void maintainMenuHeadset(){
 if(!ready || audioBusy() || menuAudioActive())return;
 standby=true;
 if(menuHeadsetReady()){retries=0;retryAt=0;return;}
 if(paging || slc!=ESP_HF_CONNECTION_STATE_DISCONNECTED)return;
 uint32_t now=millis();
 if(retryAt && int32_t(now-retryAt)<0)return;
 if(!ensureProfile()){retryAt=now+10000;return;}
 if(!hfpReady)return;
 // SPP already owns the physical link. Page only this speaker and never
 // submit a second request while the first one is in progress.
 retryAt=now+(retries==0?2500:retries==1?6000:30000);
 if(retries<2)++retries;
 paging=true;
 if(esp_hf_ag_slc_connect(peer)!=ESP_OK)paging=false;
}
bool parkMenuHeadset(){
 standby=false;
 if(audioBusy() || menuAudioActive())return false;
 uint32_t start=millis();
 while(paging && millis()-start<800)delay(10);
 if(paging)return false;
 if(slc && esp_hf_ag_slc_disconnect(peer)!=ESP_OK)return false;
 while(slc && millis()-start<1500)delay(10);
 if(slc || audio || enabled)return false;
 if(hfpRequested){
   if(!hfpReady || esp_hf_ag_deinit()!=ESP_OK)return false;
   for(unsigned i=0;i<60 && hfpReady;i++)delay(10);
   if(hfpReady)return false;
   hfpRequested=false;
 }
 retryAt=0;retries=0;
 return true;
}
bool releaseMenuAudio(){
  if(audioBusy() || slc || audio || enabled || hfpRequested || hfpReady ||
     musicReady || musicState || tgtInit || tgtLink)return false;
  if(clockTick && (esp_timer_is_active(clockTick) || esp_timer_delete(clockTick)!=ESP_OK))return false;
  clockTick=nullptr;
  ready=false;
  return true;
}
bool audioVerified() {
  // Ignore the audio start and the 0.9-1.75 s local chime.
  return goodFrames>=50 && postTonePeak>80 && postToneSamples>=24;
}
MicResult audioOutcome() {
  if(cancelled) return MicResult::Cancelled;
  if(audioVerified()) return MicResult::Signal;
  if(!hadStream && !rxSamples && !txSamples && !slc && !audio)
    return hadLink ? MicResult::NoStream : MicResult::NoLink;
  return goodFrames<50 ? MicResult::TooFewPackets : MicResult::Quiet;
}
bool playCheck(bool *canRetry) {
  if (canRetry) *canRetry=false;
  if (!ready || audioBusy()) { Serial.println("ERROR BUSY"); return false; }
  // Use the same discovery window as PLAY. A menu transaction can run
  // into Ditoo's own 5-second reconnect, so don't abort a pending link
  // at 6.5 seconds. AVRCP target is present for media, not needed by MIC.
  musicLink=true;
  const bool connected=openControls() && openMedia(12000);
  if(connected) {
    delay(500);
    chime=true;
    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
    for(unsigned i=0;i<200 && stereoFrames<94000;i++) delay(25);
  }
  const bool sent=musicStream==ESP_A2D_AUDIO_STATE_STARTED && stereoFrames>=94000;
  closeMedia();
  if (canRetry && !connected && stereoFrames==0 && !musicReady && !tgtInit &&
      musicState==ESP_A2D_CONNECTION_STATE_DISCONNECTED) *canRetry=true;
  Serial.printf("A2DP END samples=%u connected=%d sent=%d\n",unsigned(stereoFrames),int(musicState),sent);
  return sent;
}

void audioCheck(bool withMedia) {
  if (audioBusy()) { Serial.println("ERROR HFP NOT READY"); return; }
  cancelled=false; hadLink=false; hadStream=false;
  goodFrames=0; postToneSamples=0; postTonePeak=0;
  rxSamples=0; txSamples=0; peak=0; voiced=0;
  if (!ready) { Serial.println("ERROR HFP NOT READY"); return; }
  tones={};
  // Activated by the short MIC test or an explicit local USB diagnostic.
  ensureProfile();
  for(unsigned i=0;hfpRequested && !hfpReady && i<100;i++) delay(20);
  if (!hfpReady) { Serial.println("ERROR HFP INIT"); return; }
  stopRequest=false;
  needMedia=withMedia;
  gotStats=false;
  stage=Stage::Linking;
  deadline=millis()+16000;
  Serial.printf("HFP opening heap=%lu\n",(unsigned long)ESP.getFreeHeap());
  if(standby && (slc!=ESP_HF_CONNECTION_STATE_DISCONNECTED || paging))return;
  if (esp_hf_ag_slc_connect(peer)!=ESP_OK) stopRequest=true;
}
void audioStop() { cancelled=true; enabled=false; stopRequest=true; }

void audioStep() {
  uint32_t now=millis();
  if (digitalRead(0)==LOW) {
    if (!held) held=now;
    if (!latched && now-held>700) {
      latched=true;
      if (audioBusy()) audioStop(); else playCheck();
    }
  } else {
    bool tap = held && !latched && now-held>45;
    held=0; latched=false;
    if (tap && !audioBusy()) showStatusPage();
  }
  if (!audioBusy()) return;
  if (stage==Stage::Closing) {
    if (slc==0 || (int32_t)(now-deadline)>=0) {
      if (slc!=0 || audio!=0) { Serial.println("HFP forced close"); Serial.flush(); ESP.restart(); }
      if (musicLink) closeMedia();
      // A stale SDP registration after deinit of the music profile can
      // block future headset sessions. Release AG while idle.
      if (hfpReady && esp_hf_ag_deinit()==ESP_OK) {
        for(unsigned i=0;i<60 && hfpReady;i++) delay(15);
        if(!hfpReady) hfpRequested=false;
      }
      tones.report();
      Serial.printf("HFP verify good=%u after_peak=%u after_above80=%u ok=%d\n",
        unsigned(goodFrames),unsigned(postTonePeak),unsigned(postToneSamples),int(audioVerified()));
      stage=Stage::Idle;
      Serial.printf("HFP END rate=%u in=%u out=%u peak=%u above80=%u link=%d stream=%d\n",
        (unsigned)rate,(unsigned)rxSamples,(unsigned)txSamples,(unsigned)peak,(unsigned)voiced,(int)slc,(int)audio);
    }
    return;
  }
  if (stage==Stage::Draining) {
#ifdef DITOO_PAIR
    // Keep the idle service connection when only the SCO stream ended.
    if(standby && !musicLink && !audio && now-drainFrom>=200){
      stage=Stage::Idle;return;
    }
#endif
    if ((!audio && now-drainFrom>=200) || int32_t(now-deadline)>=0) {
      stage=Stage::Closing;
      if (slc!=0) esp_hf_ag_slc_disconnect(peer);
      deadline=now+2200;
    }
    return;
  }
  if (stopRequest || int32_t(now-deadline)>=0) {
    enabled=false;
    if (esp_timer_is_active(clockTick)) esp_timer_stop(clockTick);
    stage=Stage::Draining;
    drainFrom=now;
    if (slc==ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
      if(audio!=0) esp_hf_ag_vra_control(peer,ESP_HF_VR_STATE_DISABLED);
    }
    if (audio!=0) esp_hf_ag_audio_disconnect(peer);
    deadline=now+1200;
  } else if (stage==Stage::Linking && slc==ESP_HF_CONNECTION_STATE_SLC_CONNECTED && (int32_t)(now-linkedAt.load())>850) {
    if(needMedia) {
      // Finish HFP service discovery before AVRCP occupies the SDP client.
      needMedia=false;
      musicLink=true;
      if(!openControls() || !openMedia(6500)) {
        Serial.println("HFP missing A2DP");
        stopRequest=true;
        return;
      }
      for(unsigned i=0;i<120 && !tgtLink && !stopRequest;i++) delay(25);
      Serial.printf("HFP AVRCP=%d heap=%u\n",int(tgtLink),unsigned(ESP.getFreeHeap()));
      if(!tgtLink) stopRequest=true;
      linkedAt=millis();
      deadline=millis()+5000;
      return;
    }
    stage=Stage::Starting;
    deadline=now+6000;
    esp_err_t rc=esp_hf_ag_vra_control(peer,ESP_HF_VR_STATE_ENABLED);
    if (rc!=ESP_OK) stopRequest=true;
  } else if (stage==Stage::Starting && enabled) {
    stage=Stage::Running;
    deadline=now+listenMs;
#ifdef DITOO_PAIR
    // SCO now overlaps negotiation. Wroom.cpp bounds setup and the demo
    // separately (16.5 s + 12 s). This is only the outer hardware guard.
#ifdef DITOO_LIVE
    // The pair task checks call state and both audio clocks continuously.
    // Renew only while the same call is still requested.
    if(pairvoice::selected)deadline=now+40000;
#else
    if(pairvoice::selected)deadline=now+30000;
#endif
#endif

#if defined(DITOO_LIVE) && defined(DITOO_PAIR)
  } else if(stage==Stage::Running && pairvoice::selected && pairvoice::requested){
    deadline=now+2000;
#endif
  } else if (stage==Stage::Running && !gotStats && int32_t(deadline-now)<600) {
    gotStats=true;
    esp_hf_ag_pkt_stat_nums_get(activeHandle);
  }
}
