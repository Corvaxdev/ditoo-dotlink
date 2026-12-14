// Arduino-ESP32 3.3.12. Application and transport are kept in separate translation units.
#include "bridge.h"

void setup() { gatewayBegin(); }
void loop()  { gatewayStep(); }
