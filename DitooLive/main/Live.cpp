#include "Pair.h"
#include "LiveCall.h"
#include "Delegation.h"
#include "Pcm.h"
#include "Silence.h"
#include <esp_wifi.h>
#include <esp_psram.h>
#include <freertos/queue.h>
#include <live_esp32.h>
#include <nvs.h>

namespace livecall {
using pairlink::Serial;
using pairlink::millis;
struct Block {uint8_t bytes[160];};
static QueueHandle_t mic=nullptr,speaker=nullptr;
static pcm::Input input;
static pcm::Output output;
static std::atomic<bool> opened{false},permitted{false},localAudio{false};
static std::atomic<unsigned> welcomes{0},welcomeErrors{0};
static bool welcomeReady(){
  return permitted.load() && (pairlink::peerFlags.load() & pairlink::SpokenWelcome);
}
static std::atomic<uint32_t> txLost{0},rxLost{0},preroll{0},trimmed{0},maxQueued{0};
static live_esp32_status_t status{};
static bool initialized=false,requested=false,diagnostic=false;
static uint32_t nextCheck=0,drainAt=0,starts=0;
static Silence silence;
static bool idleEnd=false;
// Stop/Ended frees the local handset. A receipt belongs to a single SDK
// attempt and is only final when the SDK has drained and released it.
static struct {
  bool pending=false,finalized=false;
  uint32_t since=0,wait=0,confirmed=0,unconfirmed=0,noSession=0;
  int seconds=-1;
} receipt;
static char key[256]{},pending[sizeof(key)]{};
static size_t used=0;
static uint32_t keyAt=0;
static bool entering=false;
static constexpr const char *space="ditoolive",*item="project";

static esp_err_t open(void*){
  xQueueReset(mic);xQueueReset(speaker);
  input={};output={};txLost=0;rxLost=0;preroll=0;trimmed=0;maxQueued=0;
  opened=true;
  return ESP_OK;
}
static void close(void*){
  opened=false;permitted=false;
  xQueueReset(mic);xQueueReset(speaker);
  input={};output={};
}
static esp_err_t read(void*,int16_t *dst,size_t samples){
  if(samples!=480)return ESP_ERR_INVALID_SIZE;
  Block b;
  // The 8 kHz source on WROOM is the capture clock. Before the call marker
  // is confirmed the UART carries no voice packets, so pace silence locally.
  if(xQueueReceive(mic,&b,pdMS_TO_TICKS(21))!=pdTRUE || !permitted){
    memset(dst,0,samples*sizeof(*dst));input={};return ESP_OK;
  }
  for(unsigned i=0;i<160;++i)input.interpolate(b.bytes[i],dst+3*i);
  return ESP_OK;
}
static esp_err_t write(void*,const int16_t *src,size_t samples){
  if(samples%480)return ESP_ERR_INVALID_SIZE;
  // The SDK may flush a whole prebuffer in a single call. A bounded wait
  // lets normal bursts drain without ever blocking the UART or Stop.
  while(samples){
    // The receive track runs before session.started. The greeting is gated
    // on the first authorized UART exchange, after this queue opens.
    // Do not fill the playout queue while the physical gate is still closed.
    if(!permitted && !localAudio){preroll+=samples/480;return ESP_OK;}
    Block b;
    unsigned queued=uxQueueMessagesWaiting(speaker);
    if(queued>maxQueued)maxQueued=queued;
    bool quiet=true;
    for(auto &v:b.bytes){
      v=output.decimate(src);src+=3;
      // Only digital silence (PCMU magnitude 0) may shorten a backlog.
      quiet &= (v&0x7f)==0x7f;
    }
    if(queued>=4 && quiet && !localAudio)++trimmed;
    else if(xQueueSend(speaker,&b,pdMS_TO_TICKS(40))!=pdTRUE)++rxLost;
    samples-=480;
  }
  return ESP_OK;
}
static bool valid(const char *s){
  size_t n=strnlen(s,sizeof(key));
  if(n<40 || n>=sizeof(key) || strncmp(s,"sk-proj-",8))return false;
  for(size_t i=8;i<n;++i){
    char c=s[i];
    if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'))return false;
  }
  return true;
}
static bool init(){
  if(initialized)return true;
  if(!mic || !speaker || !valid(key) || !esp_psram_is_initialized())return false;
  live_esp32_config_t cfg{};
  cfg.api_key=key;
  delegation::configure(cfg);
  cfg.greeting="Привет! Я слушаю.";
  cfg.greeting_ready=welcomeReady;
  cfg.greeting_sent=[](bool ok){if(ok)++welcomes;else ++welcomeErrors;};
  cfg.playout_buffer_ms=80;
  cfg.audio_open=open;cfg.audio_close=close;cfg.read=read;cfg.write=write;
  live_esp32_preconnect(false);
  initialized=live_esp32_init(&cfg)==ESP_OK;
  return initialized;
}
void begin(){
  mic=xQueueCreate(3,sizeof(Block));speaker=xQueueCreate(12,sizeof(Block));
  nvs_handle_t h;
  if(nvs_open(space,NVS_READONLY,&h)==ESP_OK){
    size_t n=sizeof(key);
    if(nvs_get_str(h,item,key,&n)!=ESP_OK || !valid(key))memset(key,0,sizeof(key));
    nvs_close(h);
  }
  init();
}
static void clearInput(){
  entering=false;used=0;
  volatile char* p=pending;
  for(size_t i=0;i<sizeof(pending);++i)p[i]=0;
}
static bool store(){
  if(!valid(pending) || status.busy || requested)return false;
  nvs_handle_t h;
  if(nvs_open(space,NVS_READWRITE,&h)!=ESP_OK)return false;
  bool saved=nvs_set_str(h,item,pending)==ESP_OK && nvs_commit(h)==ESP_OK;
  char verify[sizeof(key)]{};size_t len=sizeof(verify);
  saved=saved && nvs_get_str(h,item,verify,&len)==ESP_OK && !strcmp(verify,pending);
  nvs_close(h);
  if(!saved)return false;
  memcpy(key,pending,sizeof(key));
  return init();
}
bool consume(int c){
  if(!entering)return false;
  if(c=='\r')return true;
  if(c=='\n'){
    bool ok=used<sizeof(pending) && store();
    clearInput();Serial.println(ok?"PAIR KEY SAVED":"PAIR KEY FAILED");
  }else if(c<33 || c>126 || used>=sizeof(pending)-1)used=sizeof(pending);
  else pending[used++]=char(c);
  return true;
}
static void refresh(){
  live_esp32_status(&status);
  if(receipt.pending && !status.busy){
    receipt.pending=false;
    receipt.wait=millis()-receipt.since;
    receipt.finalized=status.finalized;
    receipt.seconds=status.usage.seconds_available?int(status.usage.seconds):-1;
    if(status.finalized)++receipt.confirmed;
    else if(status.startup_available && status.startup_ms[LIVE_STARTUP_SESSION_STARTED]!=UINT32_MAX)
      ++receipt.unconfirmed;
    else ++receipt.noSession;
    delegation::record(starts,receipt.wait,receipt.finalized,idleEnd);
  }
  nextCheck=millis()+5;
}
void command(const char *cmd){
  if(!strcmp(cmd,"STOP")){if(initialized)live_esp32_stop();return;}
  if(requested || status.busy || entering)return;
  if(!strcmp(cmd,"HISTORY")){delegation::history();return;}
  if(!strcmp(cmd,"ROUTE")){delegation::diagnostic();return;}
  if(!strcmp(cmd,"LIVEKEY")){
    clearInput();entering=true;keyAt=millis();Serial.println("PAIR KEY WAIT");return;
  }
  if(!initialized)return;
  esp_err_t result;
  if(!strcmp(cmd,"PEER"))result=live_esp32_peer_test();
  else if(!strcmp(cmd,"JITTER")){localAudio=true;result=live_esp32_jitter_test();}
  else return;
  diagnostic=result==ESP_OK;drainAt=millis()+20;
  if(!diagnostic)localAudio=false;
  refresh();Serial.printf("PAIR LOCAL queued=%d\n",diagnostic);
}
void tick(){
  uint32_t now=millis();
  if(entering && now-keyAt>=8000){clearInput();Serial.println("PAIR KEY TIMEOUT");}
  if(!initialized)return;
  if((requested || diagnostic || status.busy) && int32_t(now-nextCheck)>=0)refresh();
  if(diagnostic){
    if(!status.busy){diagnostic=false;localAudio=false;}
    else if(int32_t(now-drainAt)>=0){
      Block b;xQueueReceive(speaker,&b,0);drainAt=now+20;
    }
  }
}
bool eligible(){
  return initialized && !entering && !diagnostic && !receipt.pending && station::online() && station::clockValid() &&
         (requested || !status.busy);
}
bool start(){
  if(!eligible() || status.busy || requested)return false;
  permitted=false;
  // Only called by a new LiveCall frame for the current boot pair.
  welcomes=welcomeErrors=0;
  delegation::begin();
  if(live_esp32_start()!=ESP_OK){delegation::stop();return false;}
  silence={};idleEnd=false;
  receipt.finalized=false;receipt.seconds=-1;receipt.wait=0;
  requested=true;++starts;refresh();
  return true;
}
bool ready(){return requested && status.active && opened;}
bool failed(){return !requested || !status.busy;}
bool ending(uint32_t now){return permitted && (idleEnd || delegation::ending(now));}
void stop(){
  if(!requested)return;
  permitted=false;requested=false;
  delegation::stop();
  receipt.since=millis();receipt.pending=true;
  live_esp32_stop();refresh();
}
void exchange(uint8_t *data){
  if(!ready()){memset(data,255,160);return;}
  permitted=true;
  if(xQueueSend(mic,data,0)!=pdTRUE){
    Block old;xQueueReceive(mic,&old,0);++txLost;
    xQueueSend(mic,data,0);
  }
  const bool micActive=Silence::input(data);
  const bool have=xQueueReceive(speaker,data,0)==pdTRUE;
  const uint32_t now=millis();
  if(silence.tick(now,status.transcript_revision,status.tool_busy || delegation::working(),
                  micActive,have?data:nullptr))idleEnd=true;
  if(!have)memset(data,255,160);
  else delegation::ending(now,data);
}
static int stage(live_startup_stage_t index){
  return status.startup_available ? int32_t(status.startup_ms[index]) : -1;
}
void info(){
  if(initialized)refresh();
  // Never print free-form SDK errors, transcript, credentials or session IDs.
  int http=0;
  if(sscanf(status.status,"Live request failed (HTTP %d)",&http)!=1)http=0;
  int local=!strcmp(status.status,"Peer lifecycle test passed")?1:
    !strcmp(status.status,"Receive-jitter test complete")?2:0;
  Serial.printf("PAIR LIVE v=1 key=%d sdk=%d busy=%d active=%d warm=%d starts=%u local=%d http=%d\n",
    valid(key),initialized,status.busy,status.active,status.preconnect_pending||status.preconnect_ready,
    unsigned(starts),local,http);
  delegation::info(status.usage);
  Serial.printf("PAIR GREETING sent=%u failed=%u\n",welcomes.load(),welcomeErrors.load());
  Serial.printf("PAIR CLOSE finalized=%d pending=%d attempt=%u confirmed=%u unconfirmed=%u not_started=%u wait_ms=%u seconds=%d idle=%d\n",
    int(receipt.finalized),int(receipt.pending),unsigned(starts),unsigned(receipt.confirmed),
    unsigned(receipt.unconfirmed),unsigned(receipt.noSession),unsigned(receipt.wait),receipt.seconds,int(idleEnd));
  Serial.printf("PAIR API tx=%u rx=%u played=%u drops=%u txq=%u rxq=%u txlost=%u rxlost=%u seconds=%d\n",
    unsigned(status.sent_packets),unsigned(status.received_packets),unsigned(status.played_samples),
    unsigned(status.dropped_packets),unsigned(status.tx_queue_drops),unsigned(status.rx_queue_drops),
    unsigned(txLost.load()),unsigned(rxLost.load()),status.usage.seconds_available?int(status.usage.seconds):-1);
  Serial.printf("PAIR PLAY preroll=%u silence=%u peak=%u rebuffer=%u\n",
    unsigned(preroll.load()),unsigned(trimmed.load()),unsigned(maxQueued.load()),unsigned(status.playout_rebuffers));
  Serial.printf("PAIR TIMING offer=%d https=%d sent=%d response=%d ice=%d dtls=%d session=%d first=%d\n",
    stage(LIVE_STARTUP_OFFER_READY),stage(LIVE_STARTUP_HTTPS_CONNECTED),stage(LIVE_STARTUP_REQUEST_SENT),
    stage(LIVE_STARTUP_RESPONSE_BODY),stage(LIVE_STARTUP_ICE_PAIRED),stage(LIVE_STARTUP_DTLS_CONNECTED),
    stage(LIVE_STARTUP_SESSION_STARTED),stage(LIVE_STARTUP_FIRST_PLAYBACK));
}
}
#include "Wake.h"
namespace pairlink {
uint32_t boardFlags(){
  return LiveApi | SpokenWelcome | (wake::ready()?uint32_t(WakeNet):0u) | (esp_psram_is_initialized()?uint32_t(ExtRam):0u) | (livecall::eligible()?uint32_t(Wifi):0u);
}
void boardInfo(){station::info();wake::info();livecall::info();}
void boardBegin(){station::begin();livecall::begin();wake::begin();}
void boardStep(){
  if(!testing)wake::idle();
  static bool fast=false;
  station::step();livecall::tick();
  bool want=station::online() && (testing || (linked && (peerFlags&Face)));
  if(want!=fast && esp_wifi_set_ps(want?WIFI_PS_NONE:WIFI_PS_MIN_MODEM)==ESP_OK)fast=want;
}
}
extern "C" void start_pair(){
  using namespace pairlink;
  if(!linkBegin()){Serial.println("PAIR FATAL uart");return;}
  boardBegin();
  // The app task is pinned to core 0. SDK voice control runs on core 1.
  vTaskPrioritySet(nullptr,5);
  for(;;){boardStep();linkStep();vTaskDelay(1);}
}
