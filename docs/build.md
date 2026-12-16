# Воспроизводимая сборка компонентов

[Главная](../README.md) · [Готовые образы и установка](../firmware/README.md) · [Условия компонентов](../THIRD_PARTY.md)

Скрипты сборки запускаются в PowerShell 7 из корня проекта. Они не читают ключи, не открывают COM-порты и не прошивают платы. Используйте отдельную рабочую папку вне исходников без пробелов. Бинарные файлы ESP могут отличаться из-за метаданных сборки.

## ESP32-WROOM-32

Проверены Arduino CLI 1.6.0 и Arduino-ESP32 4.0.0. В `$data` должен находиться каталог `packages/esp32` нужной версии. Arduino CLI должен быть в PATH или задайте `-ArduinoCli`.

```powershell
$data = Read-Host 'Arduino data'
$work = Read-Host 'Новый каталог сборки вне репозитория'
./Build-DotPair.ps1 -BuildRoot "$work/wroom" -ArduinoData $data
```

Результат `wroom/build/DotPair.ino.bin`, рядом `DotPair.ino.bootloader.bin` и `DotPair.ino.partitions.bin`. Файл `boot_app0.bin` берётся из `packages/esp32/hardware/esp32/4.0.0/tools/partitions`. Выбраны `huge_app`, 4 МБ, DIO 40 МГц. [Загрузка привязки](../DitooBridge/paired.cpp) завершается перед запуском связи. Один адрес применяется для SPP и HFP.

Для повторной компоновки с изменённым ядром распакуйте [использованные исходники Arduino](../tools/arduino-esp32-4.0.0-source.zip) в отдельную копию платформы 4.0.0, внесите изменения и укажите её каталог данных через `-ArduinoData`. Повторите сборку в новой папке с пустым кэшем.

## ESP32-S3

Проверены ESP-IDF 6.1.1 с подмодулями, Python 3.12 с зависимостями IDF, CMake, Ninja, Git и Xtensa `esp-x32/2512` из Arduino-ESP32 4.0.0. Сценарий ожидает `Scripts/python.exe` и каталог `tools` с инструментами IDF в `$pythonRoot`, включая `tools/tools/esp-rom-elfs/20260528`. Точные пути заданы в [Build-DitooLive.ps1](../Build-DitooLive.ps1). Включена Octal PSRAM.

```powershell
$idf = Read-Host 'Каталог ESP-IDF 6.1.1'
$pythonRoot = Read-Host 'Окружение Python ESP-IDF'
./Build-DitooLive.ps1 -BuildRoot "$work/s3" -IdfRoot $idf -PythonRoot $pythonRoot -ArduinoData $data -Full
```

[Подготовка](../tools/prepare_live.py) получает зафиксированную ревизию SDK и сверяет SHA-256 архивов зависимостей. [Изменения адаптера](../tools/live_decisions.patch) применяются в каталоге сборки. Модель WakeNet входит в приложение. `-Full` собирает также загрузчик, [таблицу разделов](../DotPair/partitions.csv) и начальный выбор OTA. Без него собирается только приложение `s3/native/DitooLive.bin`. Смещения для новой платы указаны в `s3/native/flasher_args.json`. Для Wi-Fi используйте [отдельный шаг настройки](../firmware/README.md).

## Ditoo Pro Hardware24

Готовый патч можно использовать без компилятора. Для сборки расширения проверены Ubuntu 24.04, GCC 15.2.0 для `nds32le-elf` и Binutils 2.45.1. Укажите префикс с `bin/nds32le-elf-gcc` и `nds32le-elf/bin`.

```sh
export TC=/opt/nds32le-elf/usr
sh DitooMenu/diag24/repair/build.sh
python3 -B DitooMenu/diag24/repair/package.py --export-patch --out rebuilt.d2patch
sha256sum rebuilt.d2patch firmware/Ditoo-1.15.1.d2patch
```

Патч содержит секции линковщика и таблицу символов. Сборка не требует заводской прошивки. Для персонализации нужен точный исходный образ. Упаковщик заменяет маркер `D2PAIR` адресом WROOM, пересчитывает контрольные суммы и проверяет границы секций. Установщик принимает только опубликованный патч и известную базу. При отличиях исследуйте карту компоновки и версию компилятора. Не отключайте проверку хеша.
