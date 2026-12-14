#pragma once
#define DITOO_SILENT_NEGOTIATION 1
#include <stddef.h>
#include <stdint.h>
uint32_t requestWait();
void deferRequests(uint32_t seconds);
void wipeRam(void *p,size_t n);
void runSession(bool silentOffer);
void checkPublic();
bool usbCancelled();
