#pragma once
#include <live_esp32.h>

namespace delegation {
void configure(live_esp32_config_t &config);
void begin();
void stop();
bool working();
bool ending(uint32_t now,const uint8_t *frame=nullptr);
void info(const live_usage_t &usage);
void record(unsigned attempt,unsigned close,bool confirmed,bool idle);
void history();
void diagnostic();
}
