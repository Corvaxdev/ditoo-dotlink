#include "driver/usb_serial_jtag.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern void start_pair(void);

void app_main(void)
{
    usb_serial_jtag_driver_config_t usb = {.rx_buffer_size = 512, .tx_buffer_size = 2048};
    // Voice operation must not require a USB host.
    usb_serial_jtag_driver_install(&usb);
    // Never auto-erase NVS. It also contains the existing radio Wi-Fi profiles.
    if (nvs_flash_init() != ESP_OK) {
        static const char error[] = "PAIR FATAL nvs\n";
        usb_serial_jtag_write_bytes(error, sizeof(error) - 1, 0);
        return;
    }
    start_pair();
}
