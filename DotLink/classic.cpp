// Ditoo's native serial port uses the same D2BR application payload as BLE,
// with the short Classic envelope. Only a single transaction may be in flight.
#include "classic.h"
#include "bridge.h"
#include <Arduino.h>
#include <esp_spp_api.h>
#include <atomic>
namespace {
enum class Phase:uint8_t{Off,Init,Ready,Discover,Found,Opening,Up,Closing,Failed};
std::atomic<Phase> phase{Phase::Off};
std::atomic<uint32_t> handle{0};
std::atomic<bool> writing{false},blocked{false},expecting{false};
std::atomic<bool> writeFailed{false};
std::atomic<uint32_t> answer{0};
uint32_t due=0;
uint8_t channel=0,address[6];
size_t used=0;
uint16_t checksum(const uint8_t* p,size_t size){
 uint16_t s=0;while(size--)s+=*p++;
 return s;
}
#ifdef DITOO_LIVE
std::atomic<bool> waking{false};
// A numbered read can be repeated once if a complete SPP reply fails its
// checksum. Hit confirmations always keep their original, unnumbered format.
static constexpr uint32_t badWake=2;
std::atomic<uint8_t> expectedTag{0};
std::atomic<bool> numbered{false};
std::atomic<uint32_t> retries{0},recovered{0};
std::atomic<uint32_t> largest{0},corrupt{0},mismatch{0},batches{0};
WakeReply voiceReply;
uint8_t frame[21+3*156];
#else
uint8_t frame[21];
#endif
void receive(uint8_t b){
 // Validate the length before appending the variable SPP payload. A wake
 // response can never complete a menu transaction (including a late reply).
 if(!used && b!=1)return;
 frame[used++]=b;
 if(used<3)return;
 unsigned len=frame[1]|(unsigned(frame[2])<<8);
 if(len<17 || len+4>sizeof(frame) || (len-17)%156 ||
    (used==4 && b!=4) || (used==5 && b!=0x37) || (used==6 && b!=0x55) ||
    (used==7 && b!='D') || (used==8 && b!='2')){used=b==1;return;}
 if(used<len+4)return;
 used=0;
 if(b!=2 || checksum(frame+1,len)!=(frame[len+1]|(uint16_t(frame[len+2])<<8))){
#ifdef DITOO_LIVE
   ++corrupt;
   if(waking && numbered && expectedTag && frame[8]=='W' && frame[9]=='K' &&
      frame[13]==expectedTag && expecting.exchange(false))answer=badWake;
#endif
   return;
 }
#ifdef DITOO_LIVE
 if(waking){
   const auto tag=expectedTag.load();
   if(frame[8]!='W' || frame[9]!='K' || (frame[13]!=tag && (frame[13] || numbered)) ||
      frame[16]!=(len-17)/156 ||
      frame[17]>3 || (frame[16] && frame[17]!=2) || !expecting.exchange(false)){++mismatch;return;}
   if(tag && frame[13]==tag)numbered=true;
   if(frame[16])++batches;
   voiceReply.id=frame[10]|(uint32_t(frame[11])<<8)|(uint32_t(frame[12])<<16);
   voiceReply.seq=frame[14]|(unsigned(frame[15])<<8);
   voiceReply.count=frame[16];voiceReply.state=frame[17];
   memcpy(voiceReply.blocks,frame+18,len-17);
   answer=1;return;
 }
#endif
 if(len!=17 || memcmp(frame+8,"BR\0\3\1\0",6) || frame[14]>10 || frame[15] ||
    !expecting.exchange(false))return;
 answer.store(0x80000000u|(uint32_t(frame[17])<<16)|(uint32_t(frame[16])<<8)|frame[14]);
}
void event(esp_spp_cb_event_t event,esp_spp_cb_param_t *p){
 switch(event){
 case ESP_SPP_INIT_EVT:phase=p->init.status==ESP_SPP_SUCCESS?Phase::Ready:Phase::Failed;break;
 case ESP_SPP_UNINIT_EVT:phase=Phase::Off;break;
 case ESP_SPP_DISCOVERY_COMP_EVT:
   if(phase!=Phase::Discover)break;
   channel=p->disc_comp.status==ESP_SPP_SUCCESS && p->disc_comp.scn_num ? p->disc_comp.scn[0]:0;
   phase=channel?Phase::Found:Phase::Failed;break;
 case ESP_SPP_OPEN_EVT:
   if(p->open.status!=ESP_SPP_SUCCESS){phase=Phase::Failed;break;}
   if(phase!=Phase::Opening || memcmp(p->open.rem_bda,address,6)){
     esp_spp_disconnect(p->open.handle);break;
   }
   used=0;blocked=false;writing=false;expecting=false;
#ifdef DITOO_LIVE
   numbered=false;expectedTag=0;
#endif
   handle=p->open.handle;phase=Phase::Up;break;
 case ESP_SPP_CLOSE_EVT:
   if(handle && handle==p->close.handle){
     handle=0;expecting=false;writing=false;phase=Phase::Ready;
   }
   break;
 case ESP_SPP_DATA_IND_EVT:
#ifdef DITOO_LIVE
   if(p->data_ind.len>largest)largest=p->data_ind.len;
#endif
   if(phase==Phase::Up && p->data_ind.handle==handle && p->data_ind.status==ESP_SPP_SUCCESS)
     for(unsigned i=0;i<p->data_ind.len;i++)receive(p->data_ind.data[i]);
   break;
 case ESP_SPP_WRITE_EVT:
   if(p->write.handle==handle){
     blocked=p->write.cong;
     if(p->write.status!=ESP_SPP_SUCCESS || p->write.len!=16)writeFailed=true;
     writing=false;
   }
   break;
 case ESP_SPP_CONG_EVT:
   if(p->cong.handle==handle)blocked=p->cong.cong;
   break;
 default:break;
 }
}
bool waitPhase(Phase busy,Phase target,unsigned ms){
 uint32_t started=millis();
 while(phase==busy && millis()-started<ms)delay(5);
 return phase==target;
}
}
bool classicInit(){
 if(phase!=Phase::Off)return false;
 esp_spp_cfg_t cfg=BT_SPP_DEFAULT_CONFIG();
 cfg.mode=ESP_SPP_MODE_CB;
 cfg.enable_l2cap_ertm=false;
 phase=Phase::Init;
 return esp_spp_register_callback(event)==ESP_OK && esp_spp_enhanced_init(&cfg)==ESP_OK &&
        waitPhase(Phase::Init,Phase::Ready,1800);
}
JoinResult classicJoin(){
 switch(phase.load()){
 case Phase::Up:return JoinResult::Connected;
 case Phase::Ready:
   copySpeakerAddress(address);
   phase=Phase::Discover;due=millis()+9000;
   if(esp_spp_start_discovery(address)==ESP_OK)return JoinResult::Waiting;
   break;
 case Phase::Found:
   phase=Phase::Opening;due=millis()+6500;
   if(esp_spp_connect(ESP_SPP_SEC_AUTHENTICATE|ESP_SPP_SEC_ENCRYPT,ESP_SPP_ROLE_MASTER,channel,address)==ESP_OK)
     return JoinResult::Waiting;
   break;
 case Phase::Discover:case Phase::Opening:
   return int32_t(millis()-due)<0?JoinResult::Waiting:JoinResult::Stalled;
 case Phase::Failed:break;
 default:return JoinResult::Stalled;
 }
 phase=Phase::Ready;
 return JoinResult::Failed;
}
bool classicLinked(){return phase==Phase::Up && handle;}
static uint32_t exchangePacket(uint8_t (&message)[16],bool wake){
 if(!classicLinked() || writing || blocked || expecting)return 0;
#ifdef DITOO_LIVE
 waking=wake;
#endif
 uint16_t sum=checksum(message+1,12);
 message[13]=uint8_t(sum);message[14]=uint8_t(sum>>8);
 answer=0;writeFailed=false;expecting=true;writing=true;
 if(esp_spp_write(handle,sizeof(message),message)!=ESP_OK){writing=false;expecting=false;return 0;}
 uint32_t start=millis();
 while(classicLinked() && !writeFailed && (!answer || writing || blocked) && millis()-start<(wake?320:1000))delay(wake?1:3);
 expecting=false;
 if(!classicLinked() || writeFailed || writing || blocked)return 0;
 return answer.load();
}
#ifdef DITOO_LIVE
void classicWakeInfo(){
 Serial.printf("PAIR SPP max=%u checksum=%u unexpected=%u batches=%u numbered=%d retries=%u recovered=%u\n",
   largest.load(),corrupt.load(),mismatch.load(),batches.load(),int(numbered.load()),retries.load(),recovered.load());
}
bool classicWake(uint32_t hit,WakeReply &reply){
 uint8_t message[16]={1,12,0,0x37,'D','2','W','K',1,uint8_t(hit!=0),uint8_t(hit),uint8_t(hit>>8),uint8_t(hit>>16),0,0,2};
 static uint8_t tag=0;
 if(!hit){
   if(!++tag)++tag;
   message[10]=tag;message[11]=0xd2;message[12]=0xa5;
 }
 expectedTag=hit?0:tag;
 auto result=exchangePacket(message,true);
 if(result==badWake && !hit && numbered && classicLinked()){
   ++retries;
   result=exchangePacket(message,true);
   if(result==1)++recovered;
 }
 if(result!=1)return false;
 reply=voiceReply;return true;
}
#endif
bool classicPoll(uint8_t net,uint16_t ticket,uint8_t result,uint8_t &view,uint16_t &tag){
 uint8_t message[16]={1,12,0,0x37,'D','2','B','R',1,net,result,uint8_t(ticket),uint8_t(ticket>>8),0,0,2};
 const uint32_t reply=exchangePacket(message,false);
 if(!reply)return false;
 view=uint8_t(reply);tag=uint16_t(reply>>8);return true;
}
bool classicDisconnect(){
 if(phase==Phase::Up){
   phase=Phase::Closing;
   if(esp_spp_disconnect(handle)!=ESP_OK)return false;
   return waitPhase(Phase::Closing,Phase::Ready,1400);
 }
 return phase==Phase::Ready || phase==Phase::Failed || phase==Phase::Off;
}
bool classicEnd(){
 if(phase==Phase::Off)return true;
 if(!classicDisconnect() || esp_spp_deinit()!=ESP_OK)return false;
 uint32_t start=millis();
 while(phase!=Phase::Off && millis()-start<1400)delay(5);
 return phase==Phase::Off;
}
