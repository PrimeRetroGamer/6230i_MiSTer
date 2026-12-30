#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Collect the corresponding source of every release binary into one archive, to publish next to each release:
#   6230i_sources_<date>.tar = this repository at HEAD, Main_MiSTer at hps/main/UPSTREAM, FFmpeg,
#   the GLib, PCRE2 and libslirp sources n6230inet is built from, and the glibc source of the cross toolchain's C
#   library; SOURCES.md lists each with its pin.
# Run in Linux (on Windows: WSL Ubuntu-24.04), after release.sh, with the same variables:
#   N6230I_WORK      Linux build directory (default ~/n6230i-release)
# N6230I_DATE overrides the date in the name.
# Needs git, curl, tar, xz and sha256sum. Every component is checked against its pin; any mismatch stops the script.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
deps=${N6230I_WORK:-$HOME/n6230i-release}/dec
date=${N6230I_DATE:-$(date +%Y%m%d)}
out=$root/releases
name=6230i_sources_$date
die() { echo "release_sources.sh: $*" >&2; exit 1; }
g() { git -c safe.directory='*' "$@"; }

# a Windows checkout seen from WSL differs only in line endings and file modes
[ -z "$(g -C "$root" -c core.autocrlf=true -c core.filemode=false status --porcelain --untracked-files=no)" ] ||
    die "the repository has uncommitted changes: the archive must match a commit"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
dst=$work/$name
mkdir -p "$dst"
manifest=$dst/SOURCES.md
cat >"$manifest" <<EOF
# Corresponding source of the 6230i_MiSTer release binaries

Each file below is the complete source of a component named in NOTICE.md, at the version the release
binaries were built from. Build steps: README.md and hps/release.sh in 6230i_MiSTer.tar.xz.

| File | Component | Version | Origin |
|---|---|---|---|
EOF
row() { printf '| `%s` | %s | %s | %s |\n' "$1" "$2" "$3" "$4" >>"$manifest"; }

# a download checked against its SHA-256
fetch() {       # file url sha256
    curl -fsSL --retry 4 --retry-all-errors --retry-delay 3 -o "$dst/$1" "$2" ||     # Debian drops old versions
        curl -fsSL -o "$dst/$1" "${2/ftp.debian.org\/debian/snapshot.debian.org/archive/debian/20261215T000000Z}"
    printf '%s  %s\n' "$3" "$dst/$1" | sha256sum -c --quiet - || die "$1: checksum mismatch"
}

head=$(g -C "$root" rev-parse HEAD)
g -C "$root" archive --format=tar --prefix=6230i_MiSTer/ "$head" | xz -T0 >"$dst/6230i_MiSTer.tar.xz"
row 6230i_MiSTer.tar.xz "this project (monitor, n6230ictl, helpers, MiSTer_6230i support code, core)" \
    "\`$head\`" "this repository"

url=$(sed -n 's/^URL=//p' "$here/main/UPSTREAM")
pin=$(sed -n 's/^COMMIT=//p' "$here/main/UPSTREAM")
g clone -q --no-checkout "${N6230I_MAIN_GIT:-$url}" "$work/main"
g -C "$work/main" archive --format=tar --prefix=Main_MiSTer/ "$pin" | xz -T0 >"$dst/Main_MiSTer.tar.xz"
row Main_MiSTer.tar.xz "Main_MiSTer, base of MiSTer_6230i (with its bundled libraries)" "\`$pin\`" "$url"

version=$(sed -n 's/^version=//p' "$here/dec/build.sh"); sum=$(sed -n 's/^sum=//p' "$here/dec/build.sh")
cp "$deps/ffmpeg-$version.tar.xz" "$dst/"
printf '%s  %s\n' "$sum" "$dst/ffmpeg-$version.tar.xz" |
    sha256sum -c --quiet - || die "ffmpeg-$version.tar.xz: checksum mismatch"
row "ffmpeg-$version.tar.xz" "FFmpeg (n6230idec)" "$version" "https://ffmpeg.org/releases/"

# n6230inet: the Debian packages hps/net/build.sh links (their source packages) and the libslirp release
d=https://ftp.debian.org/debian/pool/main
fetch glib2.0_2.74.6-2+deb12u9.dsc "$d/g/glib2.0/glib2.0_2.74.6-2+deb12u9.dsc" \
    bd8e8cd8d251c2365a02258bf4d6c44721289ac44c3a2477c140ce253bdb4b41
fetch glib2.0_2.74.6.orig.tar.xz "$d/g/glib2.0/glib2.0_2.74.6.orig.tar.xz" \
    069cf7e51cd261eb163aaf06c8d1754c6835f31252180aff5814e5afc7757fbc
fetch glib2.0_2.74.6.orig-unicode-data.tar.xz "$d/g/glib2.0/glib2.0_2.74.6.orig-unicode-data.tar.xz" \
    dabcaff9298aa111a94e580561d2f29371f3e61b356c925ec5e0792df2b11ff2
fetch glib2.0_2.74.6-2+deb12u9.debian.tar.xz "$d/g/glib2.0/glib2.0_2.74.6-2+deb12u9.debian.tar.xz" \
    ccfe76a05463099331f31fc2fde1677ce3c5e0d054112890541b511c0b3321ff
row "glib2.0_2.74.6*" "GLib (n6230inet), Debian source package" 2.74.6-2+deb12u9 "$d/g/glib2.0/"
fetch pcre2_10.42-1.dsc "$d/p/pcre2/pcre2_10.42-1.dsc" 726dafe7a8d07332d4df61edf23f384ddb158b2b263846273d1103b6b9a7c176
fetch pcre2_10.42.orig.tar.gz "$d/p/pcre2/pcre2_10.42.orig.tar.gz" \
    c33b418e3b936ee3153de2c61cc638e7e4fe3156022a5c77d0711bcbb9d64f1f
fetch pcre2_10.42-1.diff.gz "$d/p/pcre2/pcre2_10.42-1.diff.gz" \
    8267c3acacb04e8a077235f676187393e295443fc16ff46ddbe5f6476879c8cb
row "pcre2_10.42*" "PCRE2 (n6230inet), Debian source package" 10.42-1 "$d/p/pcre2/"
fetch libslirp_4.9.8.orig.tar.bz2 "$d/libs/libslirp/libslirp_4.9.8.orig.tar.bz2" \
    f801d68e0d296fea5df3bb450e5462f187d0a0c0ed9de9e49e4293007c012d2d
row libslirp_4.9.8.orig.tar.bz2 "libslirp (n6230inet)" 4.9.8 "$d/libs/libslirp/"

# the C library every Linux helper links statically: Ubuntu 24.04's libc6-armhf-cross is built from this glibc
case $(dpkg-query -W -f '${Version}' libc6-dev-armhf-cross) in
2.39-0ubuntu8cross*) ;;
*) die "another libc6-dev-armhf-cross than 2.39-0ubuntu8 is installed: pin its source here" ;;
esac
l=https://launchpad.net/ubuntu/+archive/primary/+sourcefiles/glibc/2.39-0ubuntu8
fetch glibc_2.39-0ubuntu8.dsc "$l/glibc_2.39-0ubuntu8.dsc" \
    af44b50b4aba75916f920337523d89698c465fafb720268bb87b2555000bea7a
fetch glibc_2.39.orig.tar.xz "$l/glibc_2.39.orig.tar.xz" \
    f77bd47cf8170c57365ae7bf86696c118adb3b120d3259c64c502d3dc1e2d926
fetch glibc_2.39-0ubuntu8.debian.tar.xz "$l/glibc_2.39-0ubuntu8.debian.tar.xz" \
    24d8627f34850f05554158b085499d255c67af27be9762d6a911b168852c1dd2
row "glibc_2.39*" "GNU C Library (n6230ictl, n6230idec, n6230inet), Ubuntu source package" 2.39-0ubuntu8 \
    "https://launchpad.net/ubuntu/+source/glibc/2.39-0ubuntu8"

cp "$root/NOTICE.md" "$dst/"
(cd "$dst" && sha256sum -- * >SHA256SUMS)
mkdir -p "$out"
tar -cf "$out/$name.tar" -C "$work" "$name"
ls -l "$out/$name.tar"
