#pragma once
#include <stdint.h>

// Both Bluetooth profiles use the same address. No default peer or fallback.
extern uint8_t pairedAddress[6];
extern char pairedText[18];
void loadPairedSpeaker();
void printBridgeAddress();
