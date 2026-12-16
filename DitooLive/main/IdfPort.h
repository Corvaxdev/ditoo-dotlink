#pragma once
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <esp_timer.h>
#include <esp_random.h>
#include <esp_heap_caps.h>
#include <driver/usb_serial_jtag.h>
#include <driver/uart.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Narrow IDF implementation of the I/O used by the shared binary protocol.
namespace pairlink {
using std::max;
using std::min;
inline uint32_t millis(){return uint32_t(esp_timer_get_time()/1000);}
inline uint32_t micros(){return uint32_t(esp_timer_get_time());}
struct Memory {
  uint32_t getFreeHeap() const{return heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);}
  uint32_t getMaxAllocHeap() const{return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);}
  uint32_t getMinFreeHeap() const{return heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);}
};
inline Memory ESP;
class HardwareSerial {
  static constexpr uart_port_t port=UART_NUM_1;
public:
  bool begin(int baud,int rx,int tx){
    uart_config_t p{};
    p.baud_rate=baud;p.data_bits=UART_DATA_8_BITS;p.stop_bits=UART_STOP_BITS_1;
    p.parity=UART_PARITY_DISABLE;p.flow_ctrl=UART_HW_FLOWCTRL_DISABLE;p.source_clk=UART_SCLK_DEFAULT;
    return uart_param_config(port,&p)==ESP_OK &&
      uart_set_pin(port,tx,rx,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE)==ESP_OK &&
      uart_driver_install(port,2048,512,0,nullptr,0)==ESP_OK &&
      uart_set_rx_timeout(port,2)==ESP_OK;
  }
  int available(){size_t n=0;uart_get_buffered_data_len(port,&n);return n;}
  int availableForWrite(){size_t n=0;uart_get_tx_buffer_free_size(port,&n);return n;}
  size_t write(const uint8_t* src,size_t n){return max(0,uart_write_bytes(port,src,n));}
  size_t read(uint8_t* dst,size_t n){return max(0,uart_read_bytes(port,dst,n,0));}
};
inline HardwareSerial Serial1;
class Console {
  uint8_t buf[64]{};
  int pos=0,used=0;
public:
  int available(){
    if(!usb_serial_jtag_is_driver_installed())return 0;
    if(pos>=used){pos=0;used=usb_serial_jtag_read_bytes(buf,sizeof(buf),0);}
    return max(0,used-pos);
  }
  int read(){if(pos>=used)return -1;int v=buf[pos];buf[pos++]=0;return v;}
  void printf(const char *fmt,...){
    if(!usb_serial_jtag_is_driver_installed() || !usb_serial_jtag_is_connected())return;
    char line[384];va_list ap;va_start(ap,fmt);
    int n=vsnprintf(line,sizeof(line),fmt,ap);va_end(ap);
    if(n>0)usb_serial_jtag_write_bytes(line,min(size_t(n),sizeof(line)-1),0);
  }
  void println(const char* line){printf("%s\n",line);}
};
inline Console Serial;
}
