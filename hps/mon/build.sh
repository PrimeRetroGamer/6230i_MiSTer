#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build the 6230i monitor (bare metal, Cortex-A9 core 1): hps/build/n6230imon.bin. Needs arm-none-eabi-gcc (devkitARM).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$here/../build
cc=arm-none-eabi-gcc
objcopy=arm-none-eabi-objcopy
mkdir -p "$out"
cd "$here"
# Version (n6230ist.version): build date and source commit, '+' for uncommitted changes
rev=$(git rev-parse --short=6 HEAD 2>/dev/null || echo local)
git diff --quiet HEAD -- . ../common 2>/dev/null || rev=$rev+
# the link script takes its addresses from n6230i_platform.h (ld knows no u suffix)
"$cc" -E -P -x c -I../common link.ld | sed 's/\(0x[0-9A-Fa-f]*\)u/\1/g' > "$out/n6230imon.ld"
"$cc" -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -std=gnu99 -O2 -Wall -Wextra -Werror \
    -Wno-implicit-fallthrough -ffreestanding -fno-strict-aliasing -fno-tree-loop-distribute-patterns -nostdlib -static \
    -DMON_VERSION="\"$(date +%y%m%d)-$rev\"" -Wl,-T,"$out/n6230imon.ld" -Wl,--build-id=none -Wl,--no-warn-rwx-segments \
    -o "$out/n6230imon.elf" start.S vectors.S main.c guest.c limit.c install.c present.c log.c ldst.c patch.c \
    dev.c power.c flash.c lcd.c mmc.c sim.c dsp.c snd.c tone.c music.c video.c net.c gprs.c -lgcc
"$objcopy" -O binary "$out/n6230imon.elf" "$out/n6230imon.bin"
ls -l "$out/n6230imon.bin"
