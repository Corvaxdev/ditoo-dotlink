# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.24)
set(deps "$ENV{LIVE_PEER_DEPS_DIR}")
set(sdk "$ENV{LIVE_ESP32_SDK}/components")
set(EXTRA_COMPONENT_DIRS "${deps}/mbedtls" "${deps}/esp_audio_codec" "${deps}/dl_fft" "${deps}/esp-dl"
    "${deps}/espressif__cjson" "${sdk}/live" "${deps}/live_esp32" "${sdk}/live_peer")
set(PROJECT_VER "1.10.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
# Keep local SDK paths out of __FILE__ in downloadable applications.
add_compile_options("-fmacro-prefix-map=${deps}=deps"
                    "-fmacro-prefix-map=$ENV{LIVE_ESP32_SDK}=openai-live-esp32")
project(DitooLive)
