// Capability exchange only. The diagnostic has no mic, media encoder, or incoming
// media handler. It does not claim that ICE or a DTLS-SRTP session succeeded.
#include "exchange.h"
#ifdef DITOO_SILENT_NEGOTIATION
#include <WiFi.h>
#include <lwip/sockets.h>
#include <esp_random.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/base64.h>

namespace {
int rng(void*,unsigned char *out,size_t n){esp_fill_random(out,n);return 0;}
// The certificate writer takes exactly 14 UTC digits. Use the same
// gmtime_r conversion and the already linked integer formatter.
bool utcStamp(time_t instant,char (&out)[16]){
  struct tm t{};
  if(!gmtime_r(&instant,&t) || t.tm_year < -900 || t.tm_year > 8099)return false;
  return snprintf(out,sizeof(out),"%04d%02d%02d%02d%02d%02d",
                  t.tm_year+1900,t.tm_mon+1,t.tm_mday,t.tm_hour,t.tm_min,t.tm_sec)==14;
}
struct LocalOffer {
  mbedtls_pk_context key;
  int sock=-1;
  SecureBlock pem{1024};
  LocalOffer(){mbedtls_pk_init(&key);}
  ~LocalOffer(){if(sock>=0)close(sock);mbedtls_pk_free(&key);}
  bool fingerprint(char *out){
    if (!pem.data || mbedtls_pk_setup(&key,mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) ||
        mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1,mbedtls_pk_ec(key),rng,nullptr))return false;
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_x509write_crt_set_version(&crt,MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt,MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt,&key);
    mbedtls_x509write_crt_set_issuer_key(&crt,&key);
    unsigned char serial[12];esp_fill_random(serial,sizeof(serial));serial[0]=1;
    time_t start=time(nullptr)-600, end=start+24*60*60;
    char a[16],b[16];
    int size=-1;
    if(utcStamp(start,a) && utcStamp(end,b) &&
       !mbedtls_x509write_crt_set_serial_raw(&crt,serial,sizeof(serial)) &&
       !mbedtls_x509write_crt_set_validity(&crt,a,b) &&
       !mbedtls_x509write_crt_set_subject_name(&crt,"CN=DitooBridge") &&
       !mbedtls_x509write_crt_set_issuer_name(&crt,"CN=DitooBridge"))
      size=mbedtls_x509write_crt_der(&crt,(unsigned char*)pem.data,pem.capacity,rng,nullptr);
    mbedtls_x509write_crt_free(&crt);
    unsigned char digest[32];
    if(size<1||mbedtls_sha256((unsigned char*)pem.data+pem.capacity-size,size,digest,0))return false;
    for(int i=0;i<32;++i)snprintf(out+i*3,4,i==31?"%02X":"%02X:",digest[i]);
    return true;
  }
  bool json(SecureBlock &body){
    char fp[96];
    if(!body.data||!fingerprint(fp))return false;
    sock=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    sockaddr_in local{};local.sin_family=AF_INET;
    local.sin_addr.s_addr=uint32_t(WiFi.localIP());
    socklen_t slen=sizeof(local);
    if(sock<0||bind(sock,(struct sockaddr*)&local,slen)!=0||
        getsockname(sock,(struct sockaddr*)&local,&slen)!=0)return false;
    const auto port=ntohs(local.sin_port);
    const auto addr=WiFi.localIP().toString();
    char rand[42];esp_fill_random(rand,40);
    static constexpr char alphabet[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz+/";
    for(int i=0;i<40;i++)rand[i]=alphabet[unsigned(rand[i])&63];
    rand[40]=0;
    int n=snprintf(body.data,body.capacity,
      "{\"sdp\":\"v=0\\r\\no=- %u 2 IN IP4 127.0.0.1\\r\\ns=-\\r\\nt=0 0\\r\\n"
      "a=group:BUNDLE 0\\r\\na=msid-semantic: WMS *\\r\\n"
      "m=audio %u UDP/TLS/RTP/SAVPF 0 8 111\\r\\nc=IN IP4 %s\\r\\n"
      "a=mid:0\\r\\na=recvonly\\r\\na=rtcp-mux\\r\\na=setup:actpass\\r\\n"
      "a=ice-ufrag:%.8s\\r\\na=ice-pwd:%s\\r\\na=fingerprint:sha-256 %s\\r\\n"
      "a=rtpmap:0 PCMU/8000\\r\\na=rtpmap:8 PCMA/8000\\r\\n"
      "a=rtpmap:111 opus/48000/2\\r\\na=fmtp:111 minptime=10;useinbandfec=1\\r\\n"
      "a=ptime:20\\r\\na=candidate:1 1 udp 2130706431 %s %u typ host\\r\\n"
      "a=end-of-candidates\\r\\n\",\"instant_connect\":true}",
      esp_random()&0x7fffffffu,port,addr.c_str(),rand,rand+8,fp,addr.c_str(),port);
    wipeRam(rand,sizeof(rand));
    return n>0 && n<body.capacity;
  }
};
struct Answer {
  bool sdp=false,audio=false,opus=false,pcmu=false,pcma=false,ice=false,dtls=false;
  void parse(const char *text){
    if(sdp || !text || strncmp(text,"v=0",3))return;
    sdp=true;
    const char *m=strstr(text,"\nm=audio ");
    audio=m && strncmp(m+9,"0 ",2) && !strstr(text,"\na=inactive");
    ice=strstr(text,"a=ice-ufrag:")&&strstr(text,"a=ice-pwd:");
    dtls=strstr(text,"a=fingerprint:sha-256 ");
    if(!audio)return;
    const char *end=strchr(m+1,'\n');
    if(!end)return;
    const char *list=strstr(m,"SAVPF ");
    if(!list||list>=end)return;
    list+=6;
    while(list<end){
      while(list<end && *list==' ')list++;
      if(list>=end || !isdigit(*list))break;
      char *after=nullptr;
      long pt=strtol(list,&after,10);list=after;
      if(pt==0)pcmu=true;
      if(pt==8)pcma=true;
      char key[28];snprintf(key,sizeof(key),"a=rtpmap:%ld ",pt);
      const char *def=strstr(text,key);if(!def)continue;
      def+=strlen(key);
      if(!strncasecmp(def,"opus/48000",10))opus=true;
      if(!strncasecmp(def,"PCMU/8000",9))pcmu=true;
      if(!strncasecmp(def,"PCMA/8000",9))pcma=true;
    }
  }
  void inspect(const char *value,Exchange &r) {
    if(!value)return;
    if(!strncmp(value,"v=0",3))parse(value);
    else if(!strncmp(value,"dj0w",4)) {
      size_t cap=strlen(value)+2,actual=0;
      SecureBlock binary(cap);
      if(binary.data && !mbedtls_base64_decode((unsigned char*)binary.data,cap-1,&actual,(const unsigned char*)value,strlen(value)))
          parse(binary.data);
    } else r.noteCall(value);
  }
  void scan(cJSON *item,Exchange &r,int depth=0){
    if(!item||depth>14)return;
    if(cJSON_IsString(item))inspect(item->valuestring,r);
    for(auto *child=item->child;child;child=child->next)scan(child,r,depth+1);
  }
};
}
bool silentOffer(Session &s){
  LocalOffer local;
  SecureBlock body(2050);
  if(!local.json(body)) { Serial.println("DL OFFER failed");return false; }
  char route[600],call[144]={};
  snprintf(route,sizeof(route),"/backend-api/tbo/%s/voice/calls",s.dot);
  Answer answer;
  uint32_t started;
  {
    Exchange r(24576);
    if(!r.response.data || usbCancelled())return false;
    // Only one create per user action. No retry on timeout or rejection.
    int status=r.request(route,body.data,&s);
    started=millis();
    Serial.printf("DL CREATE http=%d\n",status);
    if(status>=300 && status<500)return false;
    if(r.len){
      auto doc=r.json();
      if(doc)answer.scan(doc.get(),r);
      else if(!r.overflow)answer.inspect(r.response.data,r);
    }
    if(!acceptable(r.call,sizeof(call)-1)||strncmp(r.call,"rtc_",4)){
      Serial.println("DL CHECK_APP");return false;
    }
    strlcpy(call,r.call,sizeof(call));
  }
  Serial.printf("DL ANSWER sdp=%d audio=%d ice=%d dtls=%d PCMU=%d PCMA=%d Opus=%d\n",
     answer.sdp,answer.audio,answer.ice,answer.dtls,answer.pcmu,answer.pcma,answer.opus);
  // No attach, no ICE connectivity checks and no audio stream in this image.
#ifdef DITOO_RTC
  bool ended=finishSilentCall(s,call,started);
#else
  char path[820],duration[72];
  snprintf(path,sizeof(path),"%s/%s/stop",route,call);
  snprintf(duration,sizeof(duration),"{\"client_duration_ms\":%u}",millis()-started);
  Exchange done(0);
  int stopped=done.request(path,duration,&s);
  Serial.printf("DL STOP http=%d\n",stopped);
  wipeRam(path,sizeof(path));
  bool ended=(stopped>=200&&stopped<300)||stopped==404||stopped==410;
#endif
  wipeRam(call,sizeof(call));wipeRam(route,sizeof(route));
  if(!ended){Serial.println("DL CHECK_APP");return false;}
  return answer.audio&&answer.ice&&answer.dtls;
}
#endif
