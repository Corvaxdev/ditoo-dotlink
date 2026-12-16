#pragma once
#include <stdint.h>
namespace wake {
void begin();
bool ready();
void reset();
void info();
void idle();
bool feed(uint64_t id,uint32_t seq,const uint8_t *block);
}
