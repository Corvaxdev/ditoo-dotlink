#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <esp_err.h>

namespace delegation {
// The SDK event thread and tool worker can request a farewell.
// Only the UART owner can commit it or touch audio.
// Each state transition changes the generation, including a new call.
class EndCall {
  enum Phase:uint32_t { Off, Listening, Delegated, Pending, Committed, Exact, Mutual, MutualDelegated };
  static bool mutual(Phase p){return p==Mutual || p==MutualDelegated;}
  std::atomic<uint32_t> state{Off};
  static Phase phase(uint32_t s){return Phase(s&7);}
  static uint32_t next(uint32_t s,Phase p){return (s&~7u)+8u+p;}
  // Playout is clocked by the UART owner. The captions and tool callback
  // can be delivered AFTER the last audible frame. Retain only timing.
  uint32_t tracking=0,started=0,lastSound=0,lastArmed=0,toolAt=0;
  unsigned burst=0,quiet=0;
  bool heard=false,toolSeen=false;
  void advance(Phase to,bool lifecycle=false){
    auto s=state.load();
    do{
      if(!lifecycle && (phase(s)==Off || phase(s)==Committed))return;
      // The final user caption, delegation and worker may arrive in either
      // order. A second confirmation must not restart the playout clock.
      if((phase(s)==Exact || phase(s)==Pending) && (to==Delegated || to==Exact))return;
    }while(!state.compare_exchange_weak(s,next(s,to)));
    if(!lifecycle && (phase(s)==Pending || phase(s)==Exact || mutual(phase(s))))++cancelled;
  }
  static bool emptyObject(const char *p){
    if(!p)return false;
    constexpr char ws[]=" \t\r\n";
    p+=strspn(p,ws);
    if(*p++!='{')return false;
    p+=strspn(p,ws);
    return *p++=='}' && !p[strspn(p,ws)];
  }
public:
  std::atomic<unsigned> accepted{0},cancelled{0};
  std::atomic<bool> replied{false};
  unsigned reason=0,waitMs=0,tailMs=0,toolMs=0,via=0;
  void begin(){
    tracking=burst=quiet=reason=waitMs=tailMs=toolMs=via=0;
    heard=toolSeen=false;replied=false;accepted=cancelled=0;
    advance(Listening,true);
  }
  void stop(){advance(Off,true);}
  void delegate(){
    auto s=state.load();
    if(phase(s)==Mutual){
      state.compare_exchange_strong(s,(s&~7u)|MutualDelegated);
    }else if(phase(s)!=MutualDelegated)advance(Delegated);
  }
  // Only a provisional two-party match is withdrawn if the assistant goes
  // on speaking. Preserve both the independent local rule and SDK authority.
  void agree(bool yes){
    auto s=state.load();
    for(;;){
      auto p=phase(s);
      if(yes){
        if(p!=Listening && p!=Delegated)return;
        if(state.compare_exchange_weak(s,next(s,p==Delegated?MutualDelegated:Mutual)))return;
      }else{
        if(!mutual(p))return;
        if(state.compare_exchange_weak(s,next(s,p==MutualDelegated?Delegated:Listening))){
          ++cancelled;return;
        }
      }
    }
  }
  void match(){advance(Exact);}
  void interrupt(bool beforeDelegation=false){
    // A caption ending on the server timeline before delegation is not
    // a new turn. Withdraw a provisional local match, but let the SDK
    // finish validating a tool for that same request.
    if(!beforeDelegation){advance(Listening);return;}
    auto s=state.load();
    while(phase(s)==Exact || mutual(phase(s))){
      if(state.compare_exchange_weak(s,next(s,Delegated))){++cancelled;return;}
    }
  }
  static esp_err_t execute(void *context,const char *name,const char *args,
                           char *result,size_t capacity,bool (*aborted)(void *),void *job){
    constexpr char reply[]="Disconnect scheduled. Stay silent. Do not repeat the farewell.";
    if(!context || !name || strcmp(name,"end_call") || !emptyObject(args) ||
       !result || capacity<sizeof(reply) || !aborted)return ESP_ERR_INVALID_ARG;
    auto &call=*static_cast<EndCall *>(context);
    auto s=call.state.load();
    if((phase(s)!=Delegated && phase(s)!=Exact && phase(s)!=MutualDelegated) ||
       aborted(job))return ESP_ERR_INVALID_STATE;
    const uint32_t target=phase(s)==Delegated?next(s,Pending):((s&~7u)|Pending);
    if(!call.state.compare_exchange_strong(s,target))return ESP_ERR_INVALID_STATE;
    ++call.accepted;
    memcpy(result,reply,sizeof(reply));
    return ESP_OK;
  }
  // 20 ms frames dequeued for the handset. A missing packet never counts
  // as silence. Ignore isolated low-level codec noise and short clicks.
  bool poll(uint32_t now,const uint8_t *frame=nullptr,bool working=false){
    auto s=state.load();
    if(phase(s)==Off || phase(s)==Committed)return phase(s)==Committed;
    const bool tool=phase(s)==Pending;
    const bool pair=mutual(phase(s));
    const bool armed=tool || phase(s)==Exact || pair;
    if(frame){
      unsigned loud=0;
      for(unsigned i=0;i<160 && loud<4;++i)loud+=(frame[i]&127)<96;
      if(loud>=4){
        if(!burst || now-lastSound>160)burst=0;
        if(burst<3)++burst;
        lastSound=now;quiet=0;
      }else if(quiet<25)++quiet;
    }
    if(!armed)return false;
    if(!tracking || (s>>3)!=(tracking>>3)){
      heard=tracking && heard && now-lastArmed<=2000 && now-lastSound<=2000;
      tracking=s;started=now;toolSeen=false;
    }
    lastArmed=now;
    if(tool && !toolSeen){toolAt=now;toolSeen=true;}
    const uint32_t age=now-started,tail=now-lastSound;
    // Do not credit a prior answer merely because the caller spoke soon
    // after it. A late command needs evidence of a reply to this turn.
    if(burst>=3 && (tail<=age || (tail<=3500 && replied.load())))heard=true;
    // Do not wait for another backend response to the end_call result.
    // Give the SDK time to submit it and the caller time to continue.
    const bool settled=tool ? now-toolAt>=160 : age>=(pair?600u:1100u);
    const bool drained=heard && quiet>=25 && tail>=500 && settled;
    const bool missing=!heard && age>=((working && !tool)?4500u:3200u) &&
                       (!burst || tail>=500) && settled;
    const unsigned why=drained?1:missing?2:age>=8000?3:0;
    if(!why || !state.compare_exchange_strong(s,next(s,Committed)))return false;
    via=tool?1:pair?3:2;
    reason=why;waitMs=age;tailMs=heard?tail:0;toolMs=tool?now-toolAt:0;
    return true;
  }
};
}
