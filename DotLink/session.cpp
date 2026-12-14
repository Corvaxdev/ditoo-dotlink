#include "exchange.h"
#include "public_client.h"
#include <mbedtls/base64.h>
#include <nvs.h>
#include <esp_random.h>
#include <esp_system.h>
#include <time.h>

// Work modes run once per boot. A single '!' must survive every wait
// and validation step until the operation has unwound, including STOP.
bool usbCancelled(){
  static bool latched=false;
  while(!latched && Serial.available())if(Serial.read()=='!')latched=true;
  return latched;
}
namespace {
// A new code is possible only during explicit enrolment. Bound both the
// interval and the whole polling window without shortening server intervals.
constexpr unsigned maxApprovalSeconds=880;
unsigned approvalSeconds(cJSON *doc,const char *name,unsigned fallback){
  auto *node=field(doc,name);
  if(!node)return fallback;
  if(cJSON_IsNumber(node))return node->valueint<0?0:unsigned(node->valueint);
  const char *p=readText(doc,name);
  if(!*p)return fallback;
  unsigned v=0;
  for(;*p;++p){
    if(*p<'0'||*p>'9')return fallback;
    v=v*10+unsigned(*p-'0');
    if(v>maxApprovalSeconds)return maxApprovalSeconds+1;
  }
  return v;
}
bool requestCode(char *device,size_t n,char *user,size_t m,unsigned &interval,unsigned &lifetime){
  char body[150];
  if(snprintf(body,sizeof(body),"{\"client_id\":\"%s\"}",AUTH_CLIENT)>=sizeof(body))return false;
  Exchange resp(4096);
  int http=resp.request("/api/accounts/deviceauth/usercode",body);
  Serial.printf("DL DEVICE http=%d\n",http);
  if(http!=200)return false;
  auto doc=resp.json();
  const char *code=readText(doc.get(),"user_code");
  if(!*code)code=readText(doc.get(),"usercode");
  const char *id=readText(doc.get(),"device_auth_id");
  if(!acceptable(code,m-1) || !*id || strlen(id)>=n || strpbrk(id,"\"\\\r\n"))return false;
  interval=approvalSeconds(doc.get(),"interval",5);
  if(interval<5)interval=5;
  unsigned ttl=approvalSeconds(doc.get(),"expires_in",maxApprovalSeconds);
  lifetime=ttl<maxApprovalSeconds?ttl:maxApprovalSeconds;
  if(interval>=lifetime)return false;
  strlcpy(device,id,n);strlcpy(user,code,m);
  return true;
}
// Keep public code and client-only grant separate. Neither goes into debug output.
bool pending(SecureBlock &code,SecureBlock &verifier){
  char device[384]={},user[26]={};
  unsigned interval=5,lifetime=maxApprovalSeconds;
  if(!requestCode(device,sizeof(device),user,sizeof(user),interval,lifetime))return false;
  SecureBlock query(570);
  if(!query.data)return false;
  snprintf(query.data,query.capacity,"{\"device_auth_id\":\"%s\",\"user_code\":\"%s\"}",device,user);
  wipeRam(device,sizeof(device));
  Serial.printf("USERCODE %s\n",user);Serial.flush();
  wipeRam(user,sizeof(user));
  const uint32_t started=millis();
  unsigned fails=0;
  const uint32_t window=lifetime*1000;
  while(millis()-started<window){
    const uint32_t slept=millis(),elapsed=slept-started;
    const unsigned pause=requestWait();
    const unsigned seconds=interval>pause?interval:pause;
    if(elapsed>=window || seconds>(window-elapsed-1)/1000)return false;
    while(millis()-slept<seconds*1000){
      if(usbCancelled())return false;
      delay(100);
    }
    if(millis()-started>=window || usbCancelled())return false;
    Exchange resp(8192);
    int status=resp.request("/api/accounts/deviceauth/token",query.data);
    if(status==403||status==404||status==400){
      auto error=resp.json();
      const char *why=readText(error.get(),"error");
      if(!strcmp(why,"slow_down")){interval+=5;continue;}
      if(!strcmp(why,"authorization_pending") || (!*why && status!=400))continue;
    }
    if(status==-5 && ++fails<3){interval*=2;continue;}
    Serial.printf("DL APPROVAL http=%d\n",status);
    if(status!=200 || usbCancelled())return false;
    auto doc=resp.json();
    const char *ac=readText(doc.get(),"authorization_code");
    const char *cv=readText(doc.get(),"code_verifier");
    if(!*ac||!*cv||strlen(ac)>=code.capacity||strlen(cv)>=verifier.capacity)return false;
    strlcpy(code.data,ac,code.capacity);
    strlcpy(verifier.data,cv,verifier.capacity);
    return true;
  }
  return false;
}
bool formAdd(SecureBlock &out,const char *prefix,const char* s) {
  const char hex[]="0123456789ABCDEF";
  size_t n=strlen(out.data),len=strlen(prefix);
  if (n+len>=out.capacity)return false;
  memcpy(out.data+n,prefix,len);n+=len;
  for(const unsigned char *p=(const unsigned char*)s;*p;++p){
    if(n+3>=out.capacity)return false;
    if(isalnum(*p)||strchr("-_.~",*p))out.data[n++]=*p;
    else {out.data[n++]='%';out.data[n++]=hex[*p>>4];out.data[n++]=hex[*p&15];}
  }
  out.data[n]=0;return true;
}
// Parse only account routing data from the fresh HTTPS token response. No imported sessions.
bool bindAccount(const char *jwt, Session &s,bool identity) {
  const char *a=strchr(jwt,'.');
  if(!a)return false;
  const char *b=strchr(++a,'.');
  if(!b || b==a || b-a>12288)return false;
  size_t n=b-a;
  SecureBlock encoded(n+5),decoded(n+3);
  if(!encoded.data||!decoded.data)return false;
  for(size_t i=0;i<n;++i)encoded.data[i]=a[i]=='-'?'+':a[i]=='_'?'/':a[i];
  while(n%4)encoded.data[n++]='=';
  size_t out=0;
  if(mbedtls_base64_decode((unsigned char*)decoded.data,decoded.capacity-1,&out,(unsigned char*)encoded.data,n)!=0)return false;
  encoded.clear();
  auto doc=Document(cJSON_ParseWithLength(decoded.data,out),cJSON_Delete);
  decoded.clear();
  auto *expiry=field(doc.get(),"exp");
  if(!cJSON_IsNumber(expiry)||expiry->valuedouble<=time(nullptr)+30)return false;
  if(identity){
    const char *iss=readText(doc.get(),"iss");
    if(strcmp(iss,"https://auth.openai.com") && strcmp(iss,"https://auth.openai.com/"))return false;
    bool valid=!strcmp(readText(doc.get(),"aud"),AUTH_CLIENT);
    auto *aud=field(doc.get(),"aud");
    if(cJSON_IsArray(aud))for(auto *p=aud->child;p;p=p->next)if(cJSON_IsString(p)&&!strcmp(p->valuestring,AUTH_CLIENT))valid=true;
    if(!valid)return false;
  }
  const char *account=readText(field(doc.get(),"https://api.openai.com/auth"),"chatgpt_account_id");
  if(!*account)return true;
  if(!acceptable(account,sizeof(s.account)-1)||(s.account[0]&&strcmp(account,s.account)))return false;
  strlcpy(s.account,account,sizeof(s.account));return true;
}
struct Saved {
  uint32_t version=1;
  char account[128]={};
  char device[37]={};
  char refresh[2500]={};
  ~Saved(){wipeRam(this,sizeof(*this));}
};
class LoginStore {
  nvs_handle_t n=0;
 public:
  bool open(){return nvs_open("dotlogin",NVS_READWRITE,&n)==ESP_OK;}
  ~LoginStore(){if(n)nvs_close(n);}
  int read(Saved &x){
    size_t size=sizeof(x);
    auto rc=nvs_get_blob(n,"session",&x,&size);
    if(rc==ESP_ERR_NVS_NOT_FOUND)return 0;
    if(rc!=ESP_OK||size!=sizeof(x)||x.version!=1||x.account[127]||x.device[36]||x.refresh[2499]||
       !acceptable(x.account,127)||!acceptable(x.device,36)||!x.refresh[0])return -1;
    return 1;
  }
  bool resume(Session &s){
    size_t nbytes=s.access.capacity;
    if(nvs_get_str(n,"access",s.access.data,&nbytes)!=ESP_OK || nbytes<2 ||
       strpbrk(s.access.data,"\n\r") || !bindAccount(s.access.data,s,false))return false;
    return true;
  }
  bool commit(Saved &x,const char *next,const Session& s,bool fresh){
    bool changed=next && *next && (fresh || strcmp(next,x.refresh));
    if(changed){
      if(strlen(next)>=sizeof(x.refresh))return false;
      strlcpy(x.refresh,next,sizeof(x.refresh));
      strlcpy(x.account,s.account,sizeof(x.account));strlcpy(x.device,s.device,sizeof(x.device));
      esp_err_t st=nvs_set_blob(n,"session",&x,sizeof(x));
      if(st==ESP_ERR_NVS_NOT_ENOUGH_SPACE && nvs_erase_key(n,"access")==ESP_OK){
        nvs_commit(n); st=nvs_set_blob(n,"session",&x,sizeof(x));
      }
      if(st!=ESP_OK || nvs_commit(n)!=ESP_OK)return false;
    }
    // A cached access grant avoids needless refresh-token rotation on reboots.
    nvs_stats_t stat={};
    bool cache=nvs_get_stats(nullptr,&stat)==ESP_OK &&
      stat.free_entries>strlen(s.access.data)/32+120 && strlen(s.access.data)<3900 &&
      nvs_set_str(n,"access",s.access.data)==ESP_OK && nvs_commit(n)==ESP_OK;
    Serial.printf("DL PERSIST ok=1 cached=%d\n",cache);
    return x.refresh[0];
  }
};
bool login(Session &s,bool requireSaved=false){
  LoginStore store;
  Saved prior;
  if(!s.access.data||!store.open()){Serial.println("DL STORE error");return false;}
  int have=store.read(prior);
  if(!have && requireSaved){Serial.println("DL SIGNIN_REQUIRED");return false;}
  if(have<0){Serial.println("DL STORE invalid");return false;}
  if(have){
    strlcpy(s.account,prior.account,sizeof(s.account));strlcpy(s.device,prior.device,sizeof(s.device));
    if(store.resume(s)){Serial.println("DL RESUME cached=1");return true;}
  }
  // Cached access needs neither the refresh form nor its 10 KB allocation.
  SecureBlock body(10000);
  if(!body.data)return false;
  if(have){
    if(!formAdd(body,"grant_type=refresh_token&client_id=",AUTH_CLIENT)||
       !formAdd(body,"&refresh_token=",prior.refresh))return false;
    Serial.println("DL RESUME cached=0");
  } else {
    SecureBlock code(1536),proof(260);
    if(!code.data||!proof.data||!pending(code,proof))return false;
    if(!formAdd(body,"grant_type=authorization_code&client_id=",AUTH_CLIENT) ||
       !formAdd(body,"&redirect_uri=","https://auth.openai.com/deviceauth/callback")||
       !formAdd(body,"&code=",code.data)||!formAdd(body,"&code_verifier=",proof.data))return false;
    uint8_t bytes[16];esp_fill_random(bytes,sizeof(bytes));
    bytes[6]=(bytes[6]&15)|0x40;bytes[8]=(bytes[8]&63)|0x80;
    size_t pos=0;
    for(int i=0;i<16;++i){
      if(i==4||i==6||i==8||i==10)s.device[pos++]='-';
      snprintf(s.device+pos,3,"%02x",bytes[i]);pos+=2;
    }
  }
  Exchange tokens(20480);
  int status=tokens.request("/oauth/token",body.data,nullptr,true);
  body.clear(); // HTTP has completed. Don't hold the form during JSON parsing.
  Serial.printf("DL LOGIN http=%d\n",status);
  if(status!=200){deferRequests(60);return false;}
  auto t=tokens.json();
  // Parsed strings belong to the document. Release the raw 20 KiB before claim checks.
  tokens.response.clear();
  const char *access=readText(t.get(),"access_token");
  const char *id=readText(t.get(),"id_token");
  const char *next=readText(t.get(),"refresh_token");
  if(!*access||strlen(access)>=s.access.capacity||strpbrk(access,"\r\n")||(!have&&(!*id||!*next)))return false;
  if ((*id&&!bindAccount(id,s,true)) || !bindAccount(access,s,false)||!s.account[0])return false;
  strlcpy(s.access.data,access,s.access.capacity);
  if(!store.commit(prior,next,s,!have)){Serial.println("DL STORE error");return false;}
  Serial.println("DL BOUND");
  return true;
}
bool primary(Session &s){
  Exchange result(24576);
  int http=result.request("/backend-api/tbo/primary",nullptr,&s);
  if(http==-5 && !requestWait() && !usbCancelled()){
    Serial.println("DL RETRY primary");
    delay(1500);
    if(usbCancelled())return false;
    http=result.request("/backend-api/tbo/primary",nullptr,&s);
  }
  s.primaryHttp=http;
  if(ESP.getFreeHeap()<36000)s.closeChannel();
  Serial.printf("DL PRIMARY http=%d\n",http);
  if(http==401||http==403)deferRequests(60);
  if(http!=200)return false;
  auto doc=result.json();
  auto *sel=field(doc.get(),"selection");
  auto *profile=field(doc.get(),"profile");
  const char *scope=readText(profile,"scope");
  if((*scope && strcmp(scope,"personal")) || cJSON_IsFalse(field(profile,"created_by_me")) ||
      cJSON_IsFalse(field(profile,"is_primary")) || cJSON_IsTrue(field(profile,"is_paused")) ||
      *readText(profile,"service_account_account_user_id") || !strcmp(readText(profile,"status"),"deleting") ||
      cJSON_IsFalse(field(sel,"available")))return false;
  const char *id=readText(sel,"aeon_id"),*thread=readText(sel,"thread_id");
  const char *primaryId=readText(profile,"id");
  Serial.printf("DL CATALOG profile=%d selection=%d\n",bool(*primaryId),bool(*id));
  if(!*id)id=primaryId;
  if(!*thread)thread=readText(profile,"active_root_thread_id");
  if(!*id || (!*primaryId && !cJSON_IsTrue(field(sel,"available"))))return false;
  if(*primaryId && strcmp(id,primaryId)) {
    size_t local=strcspn(id,"~"), expected=strcspn(primaryId,"~");
    if(local!=expected || memcmp(id,primaryId,local))return false;
  }
  if(strchr(id,'~')){
    if(!acceptable(id,sizeof(s.dot)-1,true))return false;
    strlcpy(s.dot,id,sizeof(s.dot));
  } else {
    if(!acceptable(id,256)||!acceptable(thread,256))return false;
    snprintf(s.dot,sizeof(s.dot),"%s~%s",id,thread);
  }
  Serial.println("DL PERSONAL selected=1");
  return true;
}
bool execute(bool silent) {
  Session session;
  if(!login(session,silent)||usbCancelled()||!primary(session)||usbCancelled())return false;
  if(!silent)return true;
#ifdef DITOO_SILENT_NEGOTIATION
  return silentOffer(session);
#else
  return false;
#endif
}
} // namespace

void checkPublic(){
  Exchange r(8192);
  int http=r.request("/.well-known/openid-configuration");
  auto j=r.json();
  bool correct=!strcmp(readText(j.get(),"issuer"),"https://auth.openai.com");
  Serial.printf("DL PUBLIC http=%d issuer=%d heap=%u\n",http,correct,ESP.getFreeHeap());
}
void runSession(bool silent){
  bool ok=execute(silent);
  Serial.printf("DL END ok=%d\n",ok);
  Serial.flush();
  delay(60);
  ESP.restart();
}
#ifdef DITOO_RTC
bool loadBoundSession(Session &s,bool needDot){
  return login(s,true) && (!needDot||(!usbCancelled() && primary(s)));
}
#endif
