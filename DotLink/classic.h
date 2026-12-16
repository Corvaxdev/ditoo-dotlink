#pragma once
#include <stdint.h>
bool classicInit();
enum class JoinResult { Waiting,Connected,Failed,Stalled };
JoinResult classicJoin();
bool classicLinked();
bool classicPoll(uint8_t net,uint16_t ticket,uint8_t result,uint8_t &view,uint16_t &tag);
bool classicDisconnect();
bool classicEnd();
#ifdef DITOO_LIVE
struct WakeReply {
  uint32_t id;
  uint16_t seq;
  uint8_t count,state;
  uint8_t blocks[3][156];
};
bool classicWake(uint32_t hit,WakeReply &reply);
void classicWakeInfo();
#endif
