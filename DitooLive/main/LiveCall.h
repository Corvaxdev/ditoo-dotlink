#pragma once
#include <cstdint>
namespace station {
bool begin();
void step();
bool online();
bool clockValid();
void info();
}
namespace livecall {
void begin();
void tick();
bool eligible();
bool start();
bool ready();
bool failed();
bool ending(uint32_t now);
void stop();
void exchange(uint8_t *block);
bool consume(int c);
void command(const char *cmd);
void info();
}
