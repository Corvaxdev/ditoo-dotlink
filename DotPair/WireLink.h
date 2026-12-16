#pragma once
#include "Pair.h"

namespace pairlink {
// Little-endian, 20 byte header. Fixed buffers, no heap allocations in the data path.
enum class Kind:uint8_t { Hello=1, Ping, Pong, Test, Accepted, Up, Down, Stop, Ended, Reject, Ready, Media, LiveCall, WakeAudio, WakeHit, Goodbye };
// The old local demo must never start a billable call after a partial upgrade.
#ifdef DITOO_LIVE
constexpr Kind voiceRequest=Kind::LiveCall;
#else
constexpr Kind voiceRequest=Kind::Media;
#endif
struct Frame {
  Kind type;
  uint64_t id;
  uint32_t seq, sample;
  uint16_t len;
  uint8_t bytes[160];
};
constexpr uint32_t baud=921600;
inline uint32_t get32(const uint8_t *p){uint32_t x;memcpy(&x,p,4);return x;}
inline void put32(uint8_t *p,uint32_t x){memcpy(p,&x,4);}
inline uint32_t crc32c(const uint8_t *p,size_t n){
  uint32_t crc=~0u;
  while(n--){
    crc^=*p++;
    for(int k=0;k<8;++k)crc=(crc>>1)^(0x82f63b78u & (0u-(crc&1)));
  }
  return ~crc;
}
class Wire {
  HardwareSerial &uart;
  uint8_t input[185],used=0;
  bool discard=false;
  bool decode(Frame& f){
    uint8_t raw[184];
    unsigned i=0,n=0;
    while(i<used){
      unsigned count=input[i++]-1;
      if(i+count>used || n+count>sizeof(raw))return false;
      memcpy(raw+n,input+i,count);n+=count;i+=count;
      if(i<used){
        if(n==sizeof(raw))return false;
        raw[n++]=0;
      }
    }
    if(n<24 || raw[0]!=1 || raw[3] || raw[2]!=n-24)return false;
    if(get32(raw+n-4)!=crc32c(raw,n-4)){++crcErrors;return false;}
    f.type=Kind(raw[1]);f.len=raw[2];
    memcpy(&f.id,raw+4,8);f.seq=get32(raw+12);f.sample=get32(raw+16);
    memcpy(f.bytes,raw+20,f.len);
    return true;
  }
public:
  uint32_t rx=0,tx=0,invalid=0,crcErrors=0,busy=0;
  explicit Wire(HardwareSerial& s):uart(s){}
  bool begin(int rxPin,int txPin){
#if defined(DITOO_LIVE) && CONFIG_IDF_TARGET_ESP32S3
    return uart.begin(baud,rxPin,txPin);
#else
    if(uart.setRxBufferSize(2048)<2048 || uart.setTxBufferSize(512)<512)return false;
    uart.begin(baud,SERIAL_8N1,rxPin,txPin);
    return uart && uart.setRxTimeout(2);
#endif
  }
  bool send(Kind type,uint64_t id,uint32_t seq,uint32_t at,const uint8_t* src=nullptr,unsigned len=0){
    if(len>160 || (len && !src))return false;
    uint8_t raw[184]={1,uint8_t(type),uint8_t(len),0};
    memcpy(raw+4,&id,8);put32(raw+12,seq);put32(raw+16,at);
    if(len)memcpy(raw+20,src,len);
    put32(raw+20+len,crc32c(raw,20+len));
    // COBS needs exactly one code byte for payloads below 254 bytes, plus delimiter.
    uint8_t wire[186];
    unsigned code=0,j=1;
    for(unsigned i=0;i<24+len;++i){
      if(!raw[i]){wire[code]=j-code;code=j++;}
      else wire[j++]=raw[i];
    }
    wire[code]=j-code;wire[j++]=0;
    if(uart.availableForWrite()<int(j) || uart.write(wire,j)!=j){++busy;return false;}
    ++tx;return true;
  }
  template<class Handler> void receive(Handler handle){
    uint8_t buf[192];
    for(int budget=0;budget<6;++budget){
      int waiting=uart.available();
      if(waiting<=0)break;
      size_t count=uart.read(buf,min(size_t(waiting),sizeof(buf)));
      for(size_t i=0;i<count;++i){
        if(!buf[i]){
          Frame f;
          if(!discard && used){
            if(decode(f)){++rx;handle(f);}
            else ++invalid;
          }
          discard=false;used=0;
        }else if(!discard){
          if(used<sizeof(input))input[used++]=buf[i];
          else {++invalid;discard=true;}
        }
      }
    }
  }
};
}
