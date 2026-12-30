#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build n6230ictl for MiSTer's Linux (armhf): hps/build/n6230ictl. Needs arm-linux-gnueabihf-gcc (WSL Ubuntu).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$here/../build"
cd "$here"
arm-linux-gnueabihf-gcc -D_FILE_OFFSET_BITS=64 -O2 -Wall -Wextra -Werror -static -o ../build/n6230ictl \
    n6230ictl.c watch.c session.c folder.c save.c replace.c mem.c osd.c cpu1.c keys.c debug.c card.c card_store.c \
    card_log.c card_save.c n6230i_fat.c java.c firmware.c volume.c nand_store.c
echo "built $here/../build/n6230ictl"
