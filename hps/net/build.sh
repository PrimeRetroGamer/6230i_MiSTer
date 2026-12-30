#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build n6230inet, the phone's way to the Internet, for MiSTer's Linux (armhf, static): hps/build/n6230inet. Needs
# arm-linux-gnueabihf-gcc, meson, ninja, pkg-config and dpkg-deb (WSL Ubuntu). libslirp (BSD-3-Clause) and Debian's
# GLib and PCRE2 are fetched on first use into N6230I_NET_DEPS, best a Linux file system.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
deps=${N6230I_NET_DEPS:-$here/../build/net-deps}
mkdir -p "$deps/armhf" "$here/../build"
cd "$deps"
deps=$(pwd)
fetch() {                                   # PATH SHA256
    f=${1##*/}
    [ -f "$f" ] || curl -fL --retry 2 -o "$f" "https://ftp.debian.org/debian/pool/main/$1" ||
        curl -fL --retry 2 -o "$f" "https://snapshot.debian.org/archive/debian/20261215T000000Z/pool/main/$1"
    echo "$2  $f" | sha256sum -c -
}
fetch g/glib2.0/libglib2.0-dev_2.74.6-2+deb12u9_armhf.deb \
    c40d2bbff2f758a39ef2432468146b7e29af36e3cde349577e6e229a085fd752
fetch p/pcre2/libpcre2-dev_10.42-1_armhf.deb 878fdc77ee6ee3d11ada53c98bf576294c207e25bbb19c167b23917081277790
fetch libs/libslirp/libslirp_4.9.8.orig.tar.bz2 f801d68e0d296fea5df3bb450e5462f187d0a0c0ed9de9e49e4293007c012d2d
lib=$deps/armhf/usr/lib/arm-linux-gnueabihf
src=$deps/libslirp-v4.9.8
if [ ! -f slirp/build.ninja ]; then
    for f in *.deb; do dpkg-deb -x "$f" armhf; done
    tar -xf libslirp_4.9.8.orig.tar.bz2
    cat > armhf.ini <<EOF
[binaries]
c = 'arm-linux-gnueabihf-gcc'
ar = 'arm-linux-gnueabihf-ar'
pkg-config = 'pkg-config'
[host_machine]
system = 'linux'
cpu_family = 'arm'
cpu = 'cortex-a9'
endian = 'little'
[properties]
sys_root = '$deps/armhf'
pkg_config_libdir = '$lib/pkgconfig'
EOF
    meson setup slirp "$src" --cross-file armhf.ini --default-library=static --buildtype=release
fi
meson compile -C slirp slirp
arm-linux-gnueabihf-gcc -static -O2 -Wall -Wextra -Werror -I"$src/src" -Islirp -o "$here/../build/n6230inet" \
    "$here/n6230inet.c" slirp/libslirp.a "$lib/libglib-2.0.a" "$lib/libpcre2-8.a" -lm -pthread
echo "built $here/../build/n6230inet"
