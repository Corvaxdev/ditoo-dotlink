#include "exchange.h"
#include <esp_http_client.h>
#include <esp_crt_bundle.h>
#include <ctype.h>
#include <strings.h>
#include <time.h>

void wipeRam(void *p,size_t n){
  volatile uint8_t *b=(volatile uint8_t*)p;
  while(n--) *b++=0;
}
cJSON *field(cJSON* obj,const char* key) {return obj?cJSON_GetObjectItemCaseSensitive(obj,key):nullptr;}
const char* readText(cJSON *obj,const char *key){
  auto *node=field(obj,key);
  return cJSON_IsString(node) && node->valuestring ? node->valuestring : "";
}
bool acceptable(const char* s,size_t max,bool composite){
  if(!s || !*s || strlen(s)>max)return false;
  unsigned sep=0;
  for(const char *p=s;*p;++p){
    if(*p=='~'){++sep; if(p==s||!p[1])return false;}
    else if(!isalnum((unsigned char)*p)&&*p!='-'&&*p!='_')return false;
  }
  return sep==unsigned(composite);
}
void Exchange::noteCall(const char *line){
  if(!line)return;
  const char *id=strstr(line,"rtc_");
  if(!id)return;
  const char *p=id+4;
  while(isalnum((unsigned char)*p)||*p=='-'||*p=='_')++p;
  size_t n=p-id;
  if(n<6 || n>=sizeof(call))return;
  if(call[0] && (strlen(call)!=n || memcmp(call,id,n)!=0)) {call[0]='!';call[1]=0;return;}
  memcpy(call,id,n);call[n]=0;
}
// One quiet period for both hosts and all callers, including the next boot.
// UTC is checked before work starts. No tokens, IDs or NVS writes here.
namespace {
struct Quiet {uint32_t until,check;};
RTC_NOINIT_ATTR Quiet quiet;
constexpr uint32_t quietTag=0x9D6C8231;
uint32_t waitAt(uint32_t now){
  if((quiet.until^quiet.check)!=quietTag)return 0;
  if(quiet.until>now)return quiet.until-now;
  quiet={};
  return 0;
}
// Accept decimal seconds and IMF-fixdate. Avoid locale/timezone state.
uint32_t retryDelay(const char *p,uint32_t now){
  while(*p==' '||*p=='\t')++p;
  if(*p>='0'&&*p<='9'){
    uint32_t n=0;
    do{
      unsigned d=*p++-'0';
      if(n>(UINT32_MAX-d)/10)return UINT32_MAX;
      n=n*10+d;
    }while(*p>='0'&&*p<='9');
    while(*p==' '||*p=='\t')++p;
    return *p?0:n;
  }
  if(strlen(p)!=29||p[3]!=','||p[4]!=' '||p[7]!=' '||p[11]!=' '||
     p[16]!=' '||p[19]!=':'||p[22]!=':'||strcmp(p+25," GMT"))return 0;
  auto two=[&](int i)->unsigned{
    unsigned a=p[i]-'0',b=p[i+1]-'0';
    return a<10&&b<10?a*10+b:10000;
  };
  unsigned day=two(5),year=two(12)*100+two(14),h=two(17),m=two(20),s=two(23);
  if(year<1970||year>2106||!day||day>31||h>23||m>59||s>59)return 0;
  static const char months[]="JanFebMarAprMayJunJulAugSepOctNovDec";
  static const uint16_t offset[]={0,31,59,90,120,151,181,212,243,273,304,334,365};
  unsigned mon=0;
  while(mon<12 && memcmp(months+3*mon,p+8,3))++mon;
  const bool leap=year%4==0&&year!=2100; // Only non-leap century in range.
  if(mon==12||day>unsigned(offset[mon+1]-offset[mon])+(leap&&mon==1))return 0;
  uint32_t days=(year-1970)*365+(year-1969)/4-(year>2100)+offset[mon]+(leap&&mon>1)+day-1;
  uint64_t stamp=uint64_t(days)*86400+h*3600+m*60+s;
  return stamp>now && stamp<=UINT32_MAX ? uint32_t(stamp)-now : 0;
}
}
uint32_t requestWait(){return waitAt(uint32_t(time(nullptr)));}
void deferRequests(uint32_t seconds){
  uint32_t now=uint32_t(time(nullptr));
  if(!seconds||seconds<waitAt(now))return;
  // Include one partial second so a delta never expires early.
  uint32_t until=seconds>=UINT32_MAX-now?UINT32_MAX:now+seconds+1;
  quiet={until,until^quietTag};
}
static int httpOutcome(int status,bool complete,bool overflow,uint32_t retryAfter){
  // A truncated error must not look like a connection loss eligible for retry.
  if(status>=300){
    uint32_t floor=status==429?60:(status>=500||status==408)?15:0;
    if(floor||retryAfter)deferRequests(retryAfter>floor?retryAfter:floor);
    return status;
  }
  if(overflow)return -4;
  if(!complete)return status>0?-4:-5;
  return status;
}
static esp_err_t events(esp_http_client_event_t *ev){
  // The binding outlives each individual response, including cleanup callbacks.
  auto target=static_cast<Exchange**>(ev->user_data);
  if(!target || !*target)return ESP_OK;
  auto &out=**target;
  if(ev->event_id==HTTP_EVENT_ON_CONNECTED)out.connected=true;
  if(ev->event_id==HTTP_EVENT_DISCONNECTED)out.closed=true;
  if(ev->event_id==HTTP_EVENT_ON_DATA && ev->data_len>0){
    // A zero-size exchange needs only the HTTP status. Drain without storing.
    if(out.response.capacity==1)return ESP_OK;
    size_t n=ev->data_len;
    if(out.overflow || n>=out.response.capacity-out.len) {out.overflow=true;return ESP_FAIL;}
    memcpy(out.response.data+out.len,ev->data,n);out.len+=n;
    out.response.data[out.len]=0;
  }
  if(ev->event_id==HTTP_EVENT_ON_HEADER && ev->header_key && ev->header_value){
    if(!strcasecmp(ev->header_key,"Retry-After")){
      uint32_t seconds=retryDelay(ev->header_value,uint32_t(time(nullptr)));
      if(seconds>out.retryAfter)out.retryAfter=seconds;
    }
    if(!strcasecmp(ev->header_key,"location")||!strcasecmp(ev->header_key,"content-location")||
       !strcasecmp(ev->header_key,"x-call-id")||!strcasecmp(ev->header_key,"openai-call-id"))out.noteCall(ev->header_value);
  }
  return ESP_OK;
}
Document Exchange::json() {
  return Document(!overflow && len?cJSON_ParseWithLength(response.data,len):nullptr,cJSON_Delete);
}
int Exchange::request(const char *path,const char *body,Session *session,bool form){
  // Origin selection is fixed here, never read from the USB line, a response or a redirect.
  const char *host=session?"chatgpt.com":"auth.openai.com";
  if(!response.data || !path || path[0]!='/' || strchr(path,'\r')||strchr(path,'\n'))return -1;
  if(session && (strncmp(path,"/backend-api/tbo/",17)!=0 || !session->access.data ||
          !session->access.data[0] || !session->account[0]))return -2;
  if(requestWait())return -6;
  esp_http_client_config_t cfg={};
  cfg.host=host;cfg.path=path;cfg.port=443;
  cfg.method=body?HTTP_METHOD_POST:HTTP_METHOD_GET;
  cfg.transport_type=HTTP_TRANSPORT_OVER_SSL;
  cfg.crt_bundle_attach=esp_crt_bundle_attach;
  cfg.disable_auto_redirect=true;
  cfg.max_authorization_retries=-1;
  cfg.timeout_ms=10500;
  cfg.event_handler=events;
  Exchange *standalone=this;
  cfg.user_data=session?&session->active:&standalone;
  cfg.buffer_size=2048;
  cfg.buffer_size_tx=session ? strlen(session->access.data)+1536:1024;
  cfg.user_agent="DitooBridge/0.6.3 (ESP32; personal client)";
  if(session && session->channel && millis()-session->idleSince>4000)session->closeChannel();
  const bool reuse=session && session->channel;
  auto h=reuse?session->channel:esp_http_client_init(&cfg);
  if(!h)return -3;
  if(session){session->channel=nullptr;session->active=this;}
  len=0;retryAfter=0;overflow=connected=closed=false;response.data[0]=0;
  // A relative /backend-api/tbo/... path cannot select a different host.
  bool valid=!reuse || (esp_http_client_set_url(h,path)==ESP_OK &&
                         esp_http_client_set_method(h,cfg.method)==ESP_OK);
  auto hdr=[&](const char* name,const char* val) {
    if(valid)valid=esp_http_client_set_header(h,name,val)==ESP_OK;
  };
  if(!reuse){
    hdr("Accept","application/json");
    hdr("Accept-Encoding","identity");
  }
  hdr("Connection",session && session->keep?"keep-alive":"close");
  if(body) {
    hdr("Content-Type",form?"application/x-www-form-urlencoded":"application/json");
    if(esp_http_client_set_post_field(h,body,strlen(body))!=ESP_OK)valid=false;
  }
  if(session && !reuse){
    SecureBlock bearer(strlen(session->access.data)+8);
    if(bearer.data) {
      snprintf(bearer.data,bearer.capacity,"Bearer %s",session->access.data);
      hdr("Authorization",bearer.data);
      hdr("ChatGPT-Account-Id",session->account);
      hdr("OAI-Device-Id",session->device);
    }else valid=false;
  }
  auto rc=valid?esp_http_client_perform(h):ESP_FAIL;
  int status=valid?esp_http_client_get_status_code(h):0;
  bool ok=rc==ESP_OK && esp_http_client_is_complete_data_received(h);
  if(session){
    session->opens+=connected;
    session->active=nullptr;
  }
  // Never replay a POST. Relinquish an unusable channel before the next
  // distinct request. The POST buffer belongs to the caller and is wiped.
  if(session && session->keep && ok && !overflow && !closed && status>=200 && status<300 &&
     (!body || esp_http_client_set_post_field(h,nullptr,0)==ESP_OK)){
    session->channel=h;
    session->idleSince=millis();
  }else esp_http_client_cleanup(h);
  return httpOutcome(status,ok,overflow,retryAfter);
}
