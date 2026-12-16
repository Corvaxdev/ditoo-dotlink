#pragma once
#include <cstddef>
#include <live_esp32.h>
#include "Farewell.h"

namespace route {
constexpr const char *voice="gpt-live-1.1";
constexpr const char *backend="gpt-6.2-sol";
void configure(live_esp32_config_t &config);
// Inspect the SDK's serialized session without changing it.
bool validOffer(const char *body,size_t capacity);
enum class Event { Other, Started, Delegated, Working, Cancelled, SearchDone, Answer, Failed, InvalidConfig, Output, Input, Goodbye, EndOffered };
Event classify(const char *type,const char *json,size_t length,Farewell *phrase=nullptr);
}
