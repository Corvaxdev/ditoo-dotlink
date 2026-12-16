#pragma once
#include <sdkconfig.h>
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32S3
#include "IdfPort.h"
#else
#include <Arduino.h>
#endif
#include <atomic>
namespace pairlink {
extern std::atomic<bool> linked,testing;
extern std::atomic<uint32_t> peerFlags;
enum Flag:uint32_t { Spp=1, Slc=2, Sco=4, Wifi=8, ExtRam=16, Loopback=32, Face=64, LiveApi=128, WakeNet=256, SpokenWelcome=512 };
#ifdef DITOO_LIVE
constexpr uint32_t setupTimeout=35000;
#else
constexpr uint32_t setupTimeout=16000;
#endif
uint32_t boardFlags();
void boardBegin();
void boardStep();
void boardInfo();
bool linkBegin();
void linkStep();
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32
void wakeForward(uint32_t id,uint16_t seq,const uint8_t *block);
uint32_t wakeConfirmed();
void wakeCancel();
uint32_t boardDelay();
#endif
}
