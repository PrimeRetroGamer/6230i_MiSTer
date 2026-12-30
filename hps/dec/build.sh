#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build n6230idec, the decoder program, for MiSTer's Linux (armhf, static): hps/build/n6230idec. Needs
# arm-linux-gnueabihf-gcc and make (WSL Ubuntu). FFmpeg (LGPL-2.1-or-later) is fetched on first use and built in
# N6230I_DEPS, best a Linux file system.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
deps=${N6230I_DEPS:-$here/../build/deps}
version=7.1.5
sum=de668509caf9e35e3cd162473441fdb29538c6d96ed080292b3cf9e6fc5d558f
src=$deps/ffmpeg-$version
lib=$deps/ffmpeg-$version-arm
mkdir -p "$lib" "$here/../build"
if [ ! -f "$src/configure" ]; then
    tar=$deps/ffmpeg-$version.tar.xz
    [ -f "$tar" ] || curl -fL --retry 2 -o "$tar" "https://ffmpeg.org/releases/ffmpeg-$version.tar.xz"
    echo "$sum  $tar" | sha256sum -c -
    tar -xf "$tar" -C "$deps"
fi
if [ ! -f "$lib/ffbuild/config.mak" ]; then
    cd "$lib"
    "$src/configure" --enable-cross-compile --target-os=linux --arch=arm --cpu=cortex-a9 --enable-neon \
        --cross-prefix=arm-linux-gnueabihf- --disable-autodetect --disable-network --disable-everything \
        --disable-programs --disable-doc --disable-debug --disable-avformat --disable-avdevice --disable-avfilter \
        --disable-swscale --enable-swresample --enable-decoder=mp3float,aac,amrnb,pcm_s16be,h263,mpeg4 \
        --enable-parser=mpegaudio,aac
fi
make -C "$lib" -j 4 >/dev/null
arm-linux-gnueabihf-gcc -O2 -Wall -Wextra -Werror -static -I"$src" -I"$lib" \
    -o "$here/../build/n6230idec" "$here/n6230idec.c" \
    "$lib/libavcodec/libavcodec.a" "$lib/libswresample/libswresample.a" "$lib/libavutil/libavutil.a" -lm -pthread
echo "built $here/../build/n6230idec"
