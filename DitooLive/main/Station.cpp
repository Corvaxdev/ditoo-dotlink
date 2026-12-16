#include "Pair.h"
#include "LiveCall.h"
#include <ctime>
#include <esp_event.h>
#include <esp_netif.h>
#include <esp_sntp.h>
#include <esp_wifi.h>
#include <live_esp32.h>
#include <nvs.h>

namespace station {
using pairlink::millis;
// Same binary format as RadioBench. Only read the existing records, never
// migrate profiles or persist the station driver's private configuration.
struct Profile {
  uint8_t format,reserved;
  char name[33],pass[65];
  bool valid() const {
    return format==1 && name[0] && !name[32] && !pass[64] && (!pass[0] || strlen(pass)>=8);
  }
};
struct Snapshot {uint8_t version,station,volume;Profile profiles[8];};
static_assert(sizeof(Profile)==100 && sizeof(Snapshot)==803);
static Profile profiles[8]{};
static unsigned count=0,tried=0;
static bool started=false,timing=false;
static uint32_t due=0;
static std::atomic<bool> ip{false},disconnected{false},scanned{false};
enum class Phase {Delay,Scan,Join,Online};
static Phase phase=Phase::Delay;

static void load(){
  nvs_handle_t h;
  if(nvs_open("wifi2",NVS_READONLY,&h)!=ESP_OK)return;
  Snapshot snapshot{};size_t len=sizeof(snapshot);
  if(nvs_get_blob(h,"radio-v1",&snapshot,&len)==ESP_OK && len==sizeof(snapshot) &&
      snapshot.version==1 && snapshot.volume<=100){
    for(auto& p:snapshot.profiles)if(p.valid())profiles[count++]=p;
  }
  if(!count){
    for(char index='0';index<='7';++index){
      char key[]={'n','e','t',index,0};Profile p{};len=sizeof(p);
      if(nvs_get_blob(h,key,&p,&len)==ESP_OK && len==sizeof(p) && p.valid())profiles[count++]=p;
    }
  }
  nvs_close(h);
}
static void event(void*,esp_event_base_t base,int32_t id,void*){
  if(base==WIFI_EVENT && id==WIFI_EVENT_SCAN_DONE){scanned=true;return;}
  if(base==IP_EVENT && id==IP_EVENT_STA_GOT_IP){
    disconnected=false;ip=true;live_esp32_network_changed(true);
  }else if((base==WIFI_EVENT && id==WIFI_EVENT_STA_DISCONNECTED) ||
           (base==IP_EVENT && id==IP_EVENT_STA_LOST_IP)){
    ip=false;disconnected=true;live_esp32_network_changed(false);
  }
}
bool begin(){
  load();
  if(!count || esp_netif_init()!=ESP_OK || esp_event_loop_create_default()!=ESP_OK ||
     !esp_netif_create_default_wifi_sta())return false;
  wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
  init.nvs_enable=0;
  started=esp_wifi_init(&init)==ESP_OK &&
    esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,&event,nullptr)==ESP_OK &&
    esp_event_handler_register(IP_EVENT,ESP_EVENT_ANY_ID,&event,nullptr)==ESP_OK &&
    esp_wifi_set_storage(WIFI_STORAGE_RAM)==ESP_OK &&
    esp_wifi_set_mode(WIFI_MODE_STA)==ESP_OK && esp_wifi_start()==ESP_OK;
  return started;
}
bool online(){return ip.load();}
bool clockValid(){return time(nullptr)>=1767225600;}
static void wait(uint32_t delay){phase=Phase::Delay;due=millis()+delay;}
static void choose(){
  int best=-1;
  wifi_ap_record_t ap{};
  // The driver returns records in decreasing RSSI order.
  uint16_t n=0;esp_wifi_scan_get_ap_num(&n);
  for(unsigned i=0;i<n && best<0 && esp_wifi_scan_get_ap_record(&ap)==ESP_OK;++i){
    for(unsigned j=0;j<count;++j){
      if((tried&(1u<<j)) || strcmp((const char*)ap.ssid,profiles[j].name))continue;
      if((ap.authmode==WIFI_AUTH_OPEN)!=(!profiles[j].pass[0]))continue;
      best=j;break;
    }
  }
  esp_wifi_clear_ap_list();
  for(unsigned j=0;best<0 && j<count;++j)if(!(tried&(1u<<j)))best=j;
  if(best<0){tried=0;wait(20000);return;}
  tried|=1u<<best;
  auto& p=profiles[best];
  wifi_config_t cfg{};
  memcpy(cfg.sta.ssid,p.name,strlen(p.name));
  memcpy(cfg.sta.password,p.pass,strlen(p.pass));
  cfg.sta.threshold.authmode=p.pass[0]?WIFI_AUTH_WPA2_PSK:WIFI_AUTH_OPEN;
  cfg.sta.pmf_cfg.capable=true;
  disconnected=false;
  if(esp_wifi_set_config(WIFI_IF_STA,&cfg)!=ESP_OK || esp_wifi_connect()!=ESP_OK){
    wait(900);return;
  }
  due=millis()+10000;phase=Phase::Join;
}
void step(){
  if(!started)return;
  if(ip){
    if(phase!=Phase::Online){
      phase=Phase::Online;tried=0;
      if(!timing){
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0,"pool.ntp.org");
#if CONFIG_LWIP_SNTP_MAX_SERVERS > 1
        esp_sntp_setservername(1,"time.cloudflare.com");
#endif
        esp_sntp_init();timing=true;
      }
    }
    return;
  }
  if(phase==Phase::Online){wait(500);return;}
  bool expired=int32_t(millis()-due)>=0;
  if(phase==Phase::Scan){
    if(scanned.exchange(false)){choose();return;}
    if(expired){esp_wifi_scan_stop();esp_wifi_clear_ap_list();wait(1500);}
  }else if(phase==Phase::Join){
    if(disconnected || expired){esp_wifi_disconnect();wait(500);}
  }else if(expired){
    scanned=false;
    if(esp_wifi_scan_start(nullptr,false)==ESP_OK){phase=Phase::Scan;due=millis()+6500;}
    else wait(1500);
  }
}
void info(){
  pairlink::Serial.printf("PAIR NET started=%d profiles=%u ip=%d time=%d psram=%u\n",
    started,count,online(),clockValid(),unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
}
}
