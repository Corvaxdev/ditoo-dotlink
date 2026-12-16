#pragma once
#include <Arduino.h>
#include <atomic>
namespace pairvoice {
// Requested on a confirmed physical ticket. Only the SCO owner changes
// selected, and only while its hardware callbacks are stopped.
extern std::atomic<bool> selected,requested,accepted,ready,failed,goodbye;
void begin();
bool releaseAudio();
void mute();
void end();
bool markerSeen();
bool authorizedNow();
bool hungUp();
uint32_t inCount();
uint32_t outCount();
uint32_t returned();
void report();
void input(const uint8_t*,uint32_t);
uint32_t output(uint8_t*,uint32_t);
unsigned take(uint8_t* bytes);
void feed(const uint8_t* bytes);
}
