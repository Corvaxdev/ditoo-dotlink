#pragma once
#include <Arduino.h>

void gatewayBegin();
void gatewayStep();
bool speakerBegin();
bool audioBegin();
// Optional Classic menu. No SCO or microphone in standby.
bool menuHeadsetReady();
void maintainMenuHeadset();
bool parkMenuHeadset();
bool menuAudioActive();
void copySpeakerAddress(uint8_t out[6]);
// One-way transition from the idle menu to a work session. A reboot
// restores BLE after the session finishes.
bool releaseMenuAudio();
bool releaseMenuBluetooth();
bool audioBusy();
void audioStep();
void audioCheck(bool withMedia = false);
bool playCheck(bool *canRetry=nullptr);
void audioStop();
bool audioVerified();
enum class MicResult : uint8_t { Idle, Signal, NoLink, NoStream, TooFewPackets, Quiet, Cancelled };
MicResult audioOutcome();

struct Reading {
  uint32_t base = 0, build = 0;
  int level = -1, maxLevel = -1, external = -1;
  bool clockAck = false;
};

// One short session. Release the radio link afterwards for the Divoom app.
bool speakerPoll(Reading &reading, bool setTime, bool page=false);
void showStatusPage();
// A caller that requests a burst must release the link before classic audio.
bool dotLinked();
void releaseDot();
bool pollDot(uint8_t network, uint16_t finished, uint8_t result, uint8_t &view, uint16_t &ticket, bool keep=false);
