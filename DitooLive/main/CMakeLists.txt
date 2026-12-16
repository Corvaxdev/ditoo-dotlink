set(sr "$ENV{LIVE_PEER_DEPS_DIR}/esp-sr")
idf_component_register(SRCS "DitooLive.c" "Station.cpp" "Live.cpp" "Route.cpp" "Delegation.cpp" "../../DotPair/Pair.cpp"
    "Wake.cpp" "${sr}/src/model_path.c" "${sr}/src/esp_sr_debug.c"
    EMBED_FILES "${sr}/privetesp.bin"
    PRIV_INCLUDE_DIRS "${sr}/src/include" "${sr}/include/esp32s3"
    PRIV_REQUIRES spiffs spi_flash esp_partition dl_fft esp-dl
    INCLUDE_DIRS "." "../../DotPair"
    REQUIRES live_esp32 esp_wifi esp_netif nvs_flash esp_psram esp_driver_usb_serial_jtag esp_driver_uart esp_event esp_timer lwip esp_system espressif__cjson)
target_compile_definitions(${COMPONENT_LIB} PRIVATE DITOO_LIVE=1)
include("$ENV{LIVE_PEER_DEPS_DIR}/esp-dl/cmake/compile_register.cmake")
esp_dl_compile_add_yml("${sr}/tool/esp-sr-req.yml")
# IDF places the prebuilt speech archives after their dependencies. Rescan
# the speech stack together so WakeNet can pull in just the kernels it uses.
idf_component_get_property(dl esp-dl COMPONENT_LIB)
idf_component_get_property(fft dl_fft COMPONENT_LIB)
foreach(lib wakenet dl_lib c_speech_features esp_audio_processor hufzip)
    list(APPEND speech_libs "${sr}/lib/esp32s3/lib${lib}.a")
endforeach()
target_link_libraries(${COMPONENT_LIB} PRIVATE "-Wl,--start-group" ${speech_libs}
    "$<TARGET_FILE:${dl}>" "$<TARGET_FILE:${fft}>"
    "$ENV{LIVE_PEER_DEPS_DIR}/esp-dl/fbs_loader/lib/esp32s3/libfbs_model.a" "-Wl,--end-group")
target_link_options(${COMPONENT_LIB} INTERFACE -Wl,-u,esp_sr_get_debug_mode)
