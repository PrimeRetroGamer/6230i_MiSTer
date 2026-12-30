#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build every program, assemble releases/ in the SD card's layout and pack it into releases/6230i_MiSTer_<date>.zip:
#   _Phone/6230i_<date>.rbf   MiSTer_6230i   games/6230i/{bin/, firmware/, memcard/, licenses/}
# Windows: run from Git Bash; the monitor is built with devkitARM, the Linux programs in WSL.
#   fpga/output_files/6230i.rbf     the core, built first (fpga/build.sh)
#   N6230I_WORK                     a Linux directory without spaces, for the other sources (~/n6230i-release)
#   N6230I_MAIN_TC, N6230I_MAIN_GIT  for MiSTer_6230i (hps/main/build.sh)
#   N6230I_DATE                     instead of today, in the core's file name
# Publish the binaries together with the source archive that hps/release_sources.sh makes (GPL and LGPL require it).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
rel=$root/releases
date=${N6230I_DATE:-$(date +%Y%m%d)}
rbf=$root/fpga/output_files/6230i.rbf
die() { echo "release.sh: $*" >&2; exit 1; }

if [ "${1:-}" = linux ]; then       # the Linux half
    work=${N6230I_WORK:-$HOME/n6230i-release}
    sh "$here/ctl/build.sh"
    N6230I_DEPS=$work/dec sh "$here/dec/build.sh"
    N6230I_NET_DEPS=$work/net sh "$here/net/build.sh"
    N6230I_MAIN_WORK=$work/main bash "$here/main/build.sh"
    exit
fi
[ -f "$rbf" ] || die "no $rbf: build the core first"
for f in $(git -C "$root" ls-files fpga); do
    if [ "$root/$f" -nt "$rbf" ]; then die "$f is newer than the core: build it again"; fi
done
PATH=/c/devkitPro/devkitARM/bin:$PATH bash "$here/mon/build.sh"
if command -v arm-linux-gnueabihf-gcc >/dev/null; then
    bash "$here/release.sh" linux
else
    # the N6230I_* values are WSL paths: Git Bash must not turn them into Windows paths on the way
    MSYS2_ENV_CONV_EXCL='*' MSYS2_ARG_CONV_EXCL='*' WSLENV=N6230I_WORK:N6230I_MAIN_TC:N6230I_MAIN_GIT \
        wsl -d Ubuntu-24.04 -- \
        bash -c "cd \"\$(wslpath '$(cygpath -m "$here")')\" && bash release.sh linux"
fi

rm -rf "$rel"/_* "$rel"/MiSTer_* "$rel/games"    # the archives of earlier releases stay
mkdir -p "$rel/_Phone" "$rel/games/6230i/bin" "$rel/games/6230i/firmware" "$rel/games/6230i/memcard" \
    "$rel/games/6230i/licenses"
cp "$rbf" "$rel/_Phone/6230i_$date.rbf"
cp "$here/build/MiSTer_6230i" "$rel/"
for f in n6230imon.bin n6230ictl n6230idec n6230inet; do cp "$here/build/$f" "$rel/games/6230i/bin/"; done
: >"$rel/games/6230i/memcard/.keep"      # the memory card folder (dot files are not on the card)
: >"$rel/games/6230i/firmware/.keep"     # where Nokia's package files go
cp -r "$root/LICENSE" "$root/NOTICE.md" "$root/LICENSES" "$rel/games/6230i/licenses/"
(cd "$rel" && find _* MiSTer_* games -type f ! -name .keep | sort | xargs md5sum)
zip=$rel/6230i_MiSTer_$date.zip
py=$(command -v python || command -v python3) || die "python is needed to pack $zip"
rm -f "$zip"
(cd "$rel" && "$py" -m zipfile -c "$zip" _Phone MiSTer_6230i games)
ls -l "$zip"
