# Компоненты и лицензии

Авторский код проекта и документация распространяются по [MIT](LICENSE). Названия компаний и устройств указывают совместимость. Проект не аффилирован с Divoom, OpenAI, Waveshare или Espressif. Доступ к облачным услугам и права на чужие материалы в лицензию проекта не входят.

## ESP32-S3

- [OpenAI Live ESP32](https://github.com/openai/openai-live-esp32/tree/fdfcc74afdaaab7c452ad2e7d8f2c62b5a02bd7e) — экспериментальный SDK, ревизия `fdfcc74afdaaab7c452ad2e7d8f2c62b5a02bd7e`. [Apache 2.0](licenses/openai-live-esp32/LICENSE), [NOTICE](licenses/openai-live-esp32/NOTICE), [уведомления производителя](https://github.com/openai/openai-live-esp32/blob/fdfcc74afdaaab7c452ad2e7d8f2c62b5a02bd7e/THIRD_PARTY_NOTICES.md). [Патч проекта](tools/live_decisions.patch) добавляет проверку параметров сеанса, получение событий и ожидание готовности гарнитуры перед приветствием. Он применяется к отдельной копии адаптера.
- [Транспорт WebRTC](licenses/openai-live-esp32/packages/peer/NOTICE) включает производные [libpeer](licenses/openai-live-esp32/packages/peer/LICENSE.libpeer), [libSRTP](licenses/openai-live-esp32/packages/peer/licenses/LICENSE.libsrtp) и [usrsctp](licenses/openai-live-esp32/packages/peer/licenses/LICENSE.usrsctp). Для [Mbed TLS](licenses/openai-live-esp32/packages/peer/licenses/LICENSE.mbedtls) 4.1.2 используется вариант Apache 2.0. Адаптации SDK для ESP-IDF применяются при сборке.
- [ESP-SR 2.6.2](licenses/esp-sr.txt) включает русскую модель WakeNet 10. Для [ESP-DL 3.3.13](licenses/esp-dl.txt) и [dl_fft 0.8.0](https://components.espressif.com/components/espressif/dl_fft/versions/0.8.0) действуют их собственные условия. Для [esp_audio_codec 2.7.0](licenses/esp-audio-codec.txt) и ESP-SR использование ограничено продукцией Espressif. Это ограничение распространяется и на включающие их образы.
- [Компонент cJSON 1.7.19~2](licenses/esp-cjson.txt) и [cJSON](licenses/cJSON.txt) распространяются по MIT. Версии и контрольные суммы сторонних архивов приведены в [сценарии подготовки](tools/prepare_live.py).

## WROOM и общие библиотеки

- [Arduino-ESP32 4.0.0](https://github.com/espressif/arduino-esp32/tree/4.0.0) — [лицензия ядра](licenses/Arduino-ESP32.md), [LGPL 2.1](licenses/LGPL-2.1.txt), [исходники ядра, варианта ESP32 и Preferences](tools/arduino-esp32-4.0.0-source.zip). Для отдельных файлов действуют их заголовки. Разрешены модификации для собственного использования и обратная разработка для отладки этих изменений. [Повторная сборка и компоновка](docs/build.md).
- [ESP-IDF v6.1.1](https://github.com/espressif/esp-idf/tree/v6.1.1) — [лицензия](licenses/ESP-IDF.txt) и уведомления для [Bluetooth](licenses/esp32-bt-lib.txt), [PHY](licenses/esp-phy-lib.txt) и [Wi-Fi](licenses/esp32-wifi-lib.txt). У отдельных библиотек действуют их собственные условия.
- Инструменты сборки, esptool, hidapi и генератор NVS устанавливаются отдельно.

## Ditoo Pro

Права на заводскую прошивку принадлежат её правообладателям. В выпуске распространяются исходники расширения и секции для локальной сборки. Точный базовый файл 24020 test предоставляет владелец устройства. В публичный комплект не включены заводской образ, персональный MVA, записи голоса, тестовые аудиофрагменты, ключи или настроенные разделы NVS.
