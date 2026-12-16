#pragma once
#include <cstdint>

namespace livecall {
// Single owner: the 20 ms exchange loop. The SDK's WebRTC standby mode
// keeps the connection open. For an unattended device, finish instead.
// Test both directions. An empty speaker queue is NOT proof of quiet.
class Silence {
  uint32_t since=0,revision=0;
  bool running=false;
  static bool audible(const uint8_t *block){
    unsigned loud=0;
    for(unsigned i=0;i<160;++i)if((block[i]&127)<96 && ++loud>=8)return true;
    return false;
  }
public:
  static constexpr uint32_t timeout=120000;
  bool tick(uint32_t now,uint32_t transcript,bool work,bool mic,const uint8_t *speaker){
    if(!running || transcript!=revision || work || mic || (speaker && audible(speaker))){
      since=now;revision=transcript;running=true;
    }
    return speaker && now-since>=timeout;
  }
  static bool input(const uint8_t *block){return audible(block);}
};
}
