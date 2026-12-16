#include "Wake.h"
#include "IdfPort.h"
#include "WakeCodec.h"
#include <esp_system.h>
#include "model_path.h"
#include "esp_wn_models.h"

extern "C" const uint8_t privetesp[] asm("_binary_privetesp_bin_start");

namespace wake {
using pairlink::Serial;
using pairlink::millis;
using pairlink::micros;
static const esp_wn_iface_t *net;
static model_iface_data_t *model;
static int16_t *pcm;
static int chunk, used;
static uint64_t event;
static uint32_t next, started, last, clips, blocks, gaps, hits, worstUs, lastMs;
static bool done;
static unsigned quiet;
static uint32_t quietAt;
static int peak;
// Only scale the idle microphone signal. SCO and Live keep their native gain.
static constexpr int inputGain=4;
static int actualThreshold;

bool ready(){return pcm!=nullptr;}
void begin(){
  auto *models=srmodel_load(privetesp);
  if(!models || models->num!=1 || strcmp(models->model_name[0],"wn10_ru_privetesp"))return;
  const char *name=models->model_name[0];
  net=esp_wn_handle_from_name(name);
  if(!net)return;
  if(!(model=net->create(name,DET_MODE_95)))return;
  // The model quantizes 0.600 to about 0.595. Expose the value in INFO.
  net->set_det_threshold(model,0.600f,1);
  actualThreshold=int(1000*net->get_det_threshold(model,1));
  chunk=net->get_samp_chunksize(model);
  if(net->get_samp_rate(model)==16000 && net->get_channel_num(model)==1 && chunk>0 && chunk<=2048)
    pcm=(int16_t*)heap_caps_aligned_calloc(16,chunk,sizeof(*pcm),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
  if(!pcm){net->destroy(model);model=nullptr;chunk=0;}
}
void reset(){
  if(!event)return;
  event=0;used=0;
  memset(pcm,0,sizeof(*pcm)*chunk);
  // Keep the streaming detector alive and discard hits on trailing silence.
  // This also avoids the clean() reset seen with the previous WN9 model.
  quiet=(24000+chunk-1)/chunk;
  quietAt=millis();
}
void info(){
  Serial.printf("PAIR WAKE model=%d chunk=%d events=%u blocks=%u gaps=%u hits=%u last_ms=%u max_us=%u peak=%d reset=%d engine=10 word=privetesp gain=%d threshold=%d\n",
    int(ready()),chunk,unsigned(clips),unsigned(blocks),unsigned(gaps),unsigned(hits),unsigned(lastMs),unsigned(worstUs),
    peak,int(esp_reset_reason()),inputGain,actualThreshold);
}
// Only called in the idle UART loop. No SDK, microphone, or network handles.
bool feed(uint64_t id,uint32_t seq,const uint8_t *p){
  if(!ready())return false;
  uint32_t now=millis();
  if(!seq && event!=id){
    reset();quiet=0;event=id;started=last=now;next=0;done=false;peak=0;++clips;
  }
  if(id!=event || done)return false;
  if(seq!=next || now-last>750 || seq>=220 || p[2]>88 || p[3]){
    ++gaps;reset();return false;
  }
  ++next;last=now;++blocks;
  WKCodec state{int16_t(p[0]|(p[1]<<8)),p[2]};
  for(unsigned i=0;i<WK_SAMPLES;i++){
    int sample=wk_decode(&state,p[4+i/2]>>((i&1)*4));
    if(abs(sample)>peak)peak=abs(sample);
    pcm[used++]=int16_t(wk_clip(sample*inputGain));
    if(used!=chunk)continue;
    used=0;
    uint32_t t=micros();
    bool detected=net->detect(model,pcm)==WAKENET_DETECTED;
    uint32_t cost=micros()-t;
    if(cost>worstUs)worstUs=cost;
    // Suppress stale edges from the previous window during pre-roll.
    if(detected && seq>=16){done=true;++hits;lastMs=millis()-started;return true;}
  }
  return false;
}
void idle(){
  if(event && millis()-last>320)reset();
  if(quiet && int32_t(millis()-quietAt)>=0){
    memset(pcm,0,sizeof(*pcm)*chunk);
    net->detect(model,pcm);
    --quiet;quietAt=millis()+4;
  }
}
}
