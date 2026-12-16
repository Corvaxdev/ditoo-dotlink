#!/bin/sh
set -eu
cd "$(dirname "$0")"
export TMPDIR="$PWD/tmp"
mkdir -p "$TMPDIR" build
: "${TC:?Set TC to the nds32le-elf toolchain prefix}"
export PATH="$TC/bin:$PATH"
export LD_LIBRARY_PATH="$TC/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
for file in ../diagnostic.c ../entry.S repair.c menu.c usb.c wake.c hooks.S; do
 name=$(basename "$file")
 nds32le-elf-gcc -B"$TC/nds32le-elf/bin/" -mcpu=d1088-spu -mabi=2 -mno-fp-as-gp -Os -ffreestanding -fno-builtin -fno-stack-protector -ffunction-sections -fdata-sections -DDIAG_BUILD_VALUE=0x00010f01U -Wall -Wextra -Werror -c "$file" -o "build/$name.o"
done
nds32le-elf-gcc -B"$TC/nds32le-elf/bin/" -mcpu=d1088-spu -mabi=2 -nostdlib -Wl,--no-relax,-T,repair.ld,-Map,build/repair.map -o build/repair.elf build/entry.S.o build/diagnostic.c.o build/repair.c.o build/menu.c.o build/usb.c.o build/wake.c.o build/hooks.S.o
nds32le-elf-objdump -d build/repair.elf > build/repair.dis
nds32le-elf-objcopy -O binary -j .text build/repair.elf build/repair.bin
nds32le-elf-objcopy -O binary -j .usb build/repair.elf build/usb.bin
nds32le-elf-objcopy -O binary -j .model build/repair.elf build/model.bin
for section in game_allowed game_default game_switch hot_open menu_priority hot_next clear pump dispatch image back present root volume cache_size cache_zero usb_rx usb_tx usb_reply usb_task hf_ready reconnect gain_mode gain_send mic sco_rx sco_tx_a sco_tx_b sco_tx_c; do
 nds32le-elf-objcopy -O binary -j .patch.$section build/repair.elf build/$section.bin
done
nds32le-elf-nm -n build/repair.elf > build/symbols.txt
sed -i 's/[[:blank:]]*$//' build/repair.map
nds32le-elf-size build/repair.elf
