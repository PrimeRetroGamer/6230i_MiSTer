#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build MiSTer_6230i: Main_MiSTer at the commit in UPSTREAM, plus n6230i.patch and support/n6230i.
# Needs git, make and the toolchain Main is built with (Arm GNU 10.2, arm-none-linux-gnueabihf-gcc) on PATH, or
# its bin directory in N6230I_MAIN_TC. The work tree must be a path without spaces (Main's makefile): N6230I_MAIN_WORK,
# default ~/n6230i-main. On Windows: run in WSL.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(cd "$here/.." && pwd)/build
work=${N6230I_MAIN_WORK:-$HOME/n6230i-main}
url=$(sed -n 's/^URL=//p' "$here/UPSTREAM")
pin=$(sed -n 's/^COMMIT=//p' "$here/UPSTREAM")
src=${N6230I_MAIN_GIT:-$url}
[ -n "${N6230I_MAIN_TC:-}" ] && PATH=$N6230I_MAIN_TC:$PATH
command -v arm-none-linux-gnueabihf-gcc >/dev/null ||
  { echo "build.sh: arm-none-linux-gnueabihf-gcc not found" >&2; exit 1; }

case $work in '' | / | *' '*) echo "build.sh: bad work directory '$work'" >&2; exit 1 ;; esac
# Only a work tree this script made is removed: it carries the mark below. Any other directory at that path is
# left alone.
mark=.n6230i-main-work
if [ -e "$work" ]; then
  [ -f "$work/$mark" ] ||
    { echo "build.sh: $work is not a work tree of this script; choose another N6230I_MAIN_WORK" >&2; exit 1; }
  rm -rf "$work"
fi
git clone -q --no-checkout "$src" "$work"
touch "$work/$mark"
git -C "$work" -c advice.detachedHead=false checkout -q --detach "$pin"
git -C "$work" apply --unidiff-zero "$here/n6230i.patch"
mkdir -p "$work/support/n6230i"
cp "$here/support/n6230i/n6230i.h" "$here/support/n6230i/n6230i.cpp" "$work/support/n6230i/"
# shared with n6230ictl and the monitor
for f in files platform status; do cp "$here/../common/n6230i_$f.h" "$work/support/n6230i/"; done
make -C "$work" -s -j"$(nproc)"
mkdir -p "$out"
cp "$work/bin/MiSTer" "$out/MiSTer_6230i"
ls -l "$out/MiSTer_6230i"
