#pragma once
#include "session.h"
#include <Arduino.h>
#include <cJSON.h>
#include <esp_http_client.h>
#include <memory>

struct SecureBlock {
  char *data;
  size_t capacity;
  explicit SecureBlock(size_t n):data(static_cast<char*>(calloc(n,1))),capacity(n){}
  void clear(){
    if(data){wipeRam(data,capacity); free(data);}
    data=nullptr;capacity=0;
  }
  ~SecureBlock(){clear();}
  SecureBlock(const SecureBlock&)=delete;
  SecureBlock& operator=(const SecureBlock&)=delete;
};
using Document=std::unique_ptr<cJSON,decltype(&cJSON_Delete)>;
const char* readText(cJSON*,const char*);
cJSON* field(cJSON*,const char*);
bool acceptable(const char *text, size_t max, bool composite=false);
struct Exchange;
struct Session {
  char account[128]={};
  char device[37]={};
  char dot[517]={};
  SecureBlock access{8193};
  // Only the three synchronous setup requests share this connection.
  // No transport survives the Session or crosses an origin/account boundary.
  esp_http_client_handle_t channel=nullptr;
  Exchange *active=nullptr;
  uint32_t idleSince=0,opens=0;
  int primaryHttp=0;
  bool keep=false;
  void closeChannel(){
    if(channel){esp_http_client_cleanup(channel);channel=nullptr;}
  }
  ~Session(){closeChannel();wipeRam(dot,sizeof(dot));wipeRam(device,sizeof(device));wipeRam(account,sizeof(account));}
};
struct Exchange {
  SecureBlock response;
  char call[144]={};
  size_t len=0;
  uint32_t retryAfter=0;
  bool overflow=false,connected=false,closed=false;
  explicit Exchange(size_t limit):response(limit+1){}
  ~Exchange(){wipeRam(call,sizeof(call));}
  int request(const char *path, const char *body=nullptr, Session *session=nullptr, bool form=false);
  Document json();
  void noteCall(const char* line);
};
#ifdef DITOO_SILENT_NEGOTIATION
bool silentOffer(Session &session);
#ifdef DITOO_RTC
bool finishSilentCall(Session &session,const char *id,uint32_t started);
#endif
#endif
