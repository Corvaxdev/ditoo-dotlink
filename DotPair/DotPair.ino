#include "Pair.h"
#include "paired.h"
#include <esp_log.h>

// UART stays serviced even while an SDP query or menu transaction is pending.
static void service(void*){
  for(;;){pairlink::linkStep();delay(1);}
}
void setup(){
  esp_log_level_set("*",ESP_LOG_NONE);
  Serial.begin(115200);
  delay(100);
  // Complete one-time local pairing before starting the USB command loop.
  loadPairedSpeaker();
  if(!pairlink::linkBegin() ||
      xTaskCreatePinnedToCore(service,"pair-wire",6144,nullptr,4,nullptr,1)!=pdPASS){
    Serial.println("PAIR FATAL uart");return;
  }
  pairlink::boardBegin();
}
void loop(){
  pairlink::boardStep();
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32
  delay(pairlink::boardDelay());
#else
  delay(5);
#endif
}
