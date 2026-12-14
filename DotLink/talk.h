#pragma once
#include <Arduino.h>
bool hfpInit();
bool hfpOpen();
// Numeric values are also used by INFO. Keep stable across firmware versions.
enum class CallEnd : uint32_t {
 Pending=0, Lever=1, /* 2 was the old duration limit */ Cancel=3, Wifi=4, Peer=5, Tx=6,
  Headset=7, NoConsent=8, Stall=9, Setup=10, Probe=11, Test=12, NoSignal=13,
 Clock=14, Cleanup=15, Unconfirmed=16, NoInbound=17
};
struct HfpTimes {uint32_t acl,slc,vra,sco,retry;};
// Counts only. No PCM, addresses, text or packet contents cross a reboot.
struct Playout {
 uint32_t gapMs,starves,padded,trimmed,dropped,peak;
 uint32_t btStats,btLost,btBad,btNone,btDiscard;
};
CallEnd hfpPump(HfpTimes &times);
void hfpMute();
bool hfpTalking();
uint32_t hfpRendered();
uint32_t hfpSignal();
void notePreflight(unsigned kind,CallEnd reason);
void printCallStats();
void hfpRx(const uint8_t*,size_t);
int hfpTx(uint8_t*,size_t);
void hfpClose(Playout *report=nullptr);
void checkRtc(bool profile=false);
bool localPair(bool audio=false);
bool benchScoStep();
bool benchScoFinish();
bool dialFromMenu(bool silent=false,uint32_t origin=0);
bool pendingHangup();
bool automaticHangup();
bool recoverVoice(bool lever);
