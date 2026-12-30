# Licensing and Legal Notices

## 1. Project license

Copyright (C) 2026 PrimeRetroGamer and contributors.

6230i_MiSTer is free software: you may redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, either version 3 of the
License, or (at your option) any later version (SPDX: `GPL-3.0-or-later`). The full text is in
[`LICENSE`](LICENSE) and [`LICENSES/GPL-3.0-or-later.txt`](LICENSES/GPL-3.0-or-later.txt).

Unless a file states otherwise, every file in this repository is covered by that license. A file
that carries its own copyright notice, license header or `SPDX-License-Identifier` is governed by
the terms stated in that file.

## 2. Third-party components

This project incorporates, adapts, links against or is built with works of third parties. **Each
such work remains the property of its respective copyright holders and continues to be governed
exclusively by its own original license.** Nothing in this repository, and no license granted for
the project as a whole, shall be construed as relicensing, sublicensing, or otherwise altering the
terms under which any third-party work is made available. Where the project license and a
third-party license differ, the third-party license prevails with respect to that third-party
work. All copyright notices, license headers and attributions found in third-party files are
retained as received and must not be removed.

### 2.1 Included in this repository

| Component | Location | Copyright | License |
|---|---|---|---|
| NGage-MiSTer (https://github.com/nortido/NGage-MiSTer; hybrid ARM core approach, monitor boot and trap entry, load/store emulation, CPU1 control, FAT builder, audio player), by way of the N70 and N79 cores | adapted in `hps/mon/start.S`, `hps/mon/vectors.S`, `hps/mon/link.ld`, `hps/mon/ldst.*`, `hps/ctl/cpu1.*`, `hps/ctl/n6230i_fat*`, `hps/common/n6230i_platform.h`, `fpga/rtl/n6230i_audio.sv` | NGage-MiSTer authors | GPL-3.0-or-later |
| ngfxe (https://github.com/defteame/ngfxe; the constant tables of the firmware's cipher; its documentation of the phone's chips was used throughout, not its code) | tables in `hps/ctl/firmware.c` | the ngfxe authors | MPL-2.0 ([text](LICENSES/MPL-2.0.txt)) |
| MiSTer framework (Template_MiSTer `sys/`, commit d6324f2, https://github.com/MiSTer-devel/Template_MiSTer) | `fpga/sys/` | Sorgelig and the MiSTer-devel contributors, as stated per file | GPL-2.0-or-later or GPL-3.0-or-later as stated per file; files that state none, under the framework's own license, GPL-2.0 ([GPL-2.0](LICENSES/GPL-2.0-or-later.txt), [GPL-3.0](LICENSES/GPL-3.0-or-later.txt)) |
| MiSTer SD card module | `fpga/sys/sd_card.sv` | as stated in the file | LGPL-3.0-or-later ([text](LICENSES/LGPL-3.0-or-later.txt)) |
| Avalon scaler (ascal) | `fpga/sys/ascal.vhd` | TEMLIB 2018-2020 | permissive notice in the file header |
| Intel/Altera PLL megafunction output | `fpga/rtl/pll.*`, `fpga/rtl/pll/`, `fpga/sys/pll*` except `pll_hdmi_adj.vhd` | Intel Corporation / Altera Corporation | Altera's megafunction notice or the Intel Program License Subscription Agreement, as stated in the file headers |

`fpga/sys/` is the upstream framework with one change: a blue OSD (`OSD_COLOR` in `osd.v`).

### 2.2 Not included in source form; fetched and linked when building the Linux programs

The source of these works is not in this repository. The build scripts (`hps/dec/build.sh`, `hps/net/build.sh`,
`hps/main/build.sh`) fetch them at the versions given below and in `hps/main/UPSTREAM`, with SHA-256 checksums or commit
pins. The libraries are statically linked into `n6230idec` and `n6230inet`; Main_MiSTer is the base of `MiSTer_6230i`.
These binaries are distributed in `releases/` and in the release archive (section 2.3). Anyone who distributes them must
comply with each license below, including providing the corresponding source code and license texts.

| Component | Copyright | License |
|---|---|---|
| FFmpeg 7.1.5, decoder build in `n6230idec` | the FFmpeg developers | LGPL-2.1-or-later ([text](LICENSES/LGPL-2.1-or-later.txt)); this software is based in part on the work of the Independent JPEG Group |
| libslirp 4.9.8 (in `n6230inet`) | Danny Gasparovski, The Regents of the University of California, Fabrice Bellard, Red Hat and others | BSD-3-Clause and MIT ([text](LICENSES/BSD-3-Clause-MIT-libslirp.txt)) |
| GLib 2.74.6, Debian 2.74.6-2+deb12u9 (in `n6230inet`) | the GLib authors | LGPL-2.1-or-later ([text](LICENSES/LGPL-2.1-or-later.txt)); other terms for parts as listed in [GLib-copyright.txt](LICENSES/GLib-copyright.txt) |
| PCRE2 10.42, Debian 10.42-1 (in `n6230inet`) | University of Cambridge; Zoltan Herczeg (sljit) | BSD-3-Clause with the binary library exception; sljit BSD-2-Clause ([text](LICENSES/PCRE2-copyright.txt)) |
| GNU C Library 2.39, Ubuntu cross toolchain (in `n6230ictl`, `n6230idec`, `n6230inet`) | Free Software Foundation and the glibc contributors | LGPL-2.1-or-later ([text](LICENSES/LGPL-2.1-or-later.txt)); other terms for parts as listed in [glibc-copyright.txt](LICENSES/glibc-copyright.txt) |
| GCC runtime libraries (libgcc, libstdc++) | Free Software Foundation | GPL-3.0 with the GCC Runtime Library Exception; no conditions on the programs linked with them |
| Main_MiSTer (base of `MiSTer_6230i`), with the code compiled into it (libchdr, dr_flac, miniz, Zstandard, sxmlc, x86 support, UEF reader, LZMA SDK, libco, MD5) | Sorgelig and the MiSTer-devel contributors; each part's authors | GPL-3.0 ([text](LICENSES/GPL-3.0-or-later.txt)); libchdr, miniz, Zstandard, sxmlc and x86 support BSD or MIT ([texts](LICENSES/Main_MiSTer-libraries.txt)); UEF reader MPL-2.0 ([text](LICENSES/MPL-2.0.txt)); the others public domain. imlib2, FreeType, libpng, zlib, bzip2 and BlueZ are the MiSTer's own shared libraries, not included |

### 2.3 Binaries in `releases/` and in a release

| File | Built from | Contains |
|---|---|---|
| `_Phone/6230i_<date>.rbf` | `fpga/` | this project and the components of 2.1 that are in `fpga/` |
| `MiSTer_6230i` | Main_MiSTer at `hps/main/UPSTREAM`, `hps/main/n6230i.patch`, `hps/main/support/n6230i/` | Main_MiSTer and its libraries (2.2) |
| `games/6230i/bin/n6230imon.bin` | `hps/mon/` | this project, and the NGage-MiSTer code of 2.1 |
| `games/6230i/bin/n6230ictl` | `hps/ctl/` | this project, the NGage-MiSTer code and the tables of 2.1, the GNU C Library |
| `games/6230i/bin/n6230idec` | `hps/dec/` | this project, FFmpeg (decoder build), the GNU C Library |
| `games/6230i/bin/n6230inet` | `hps/net/` | this project, libslirp, GLib, PCRE2, the GNU C Library |
| `games/6230i/licenses/` | `LICENSE`, `NOTICE.md`, `LICENSES/` | this notice and every license text it names |

The corresponding source of each binary is this repository at the same commit together with the third-party versions named in
2.2; `hps/release.sh` rebuilds them. `hps/release_sources.sh` collects all of it, each component checked against its pinned
commit or checksum, into `6230i_sources_<date>.tar`, which is published next to every release.

## 3. Firmware, software and content of others

This repository does **not** contain, and its authors do not distribute, any Nokia firmware, ROM
image, operating system, application, game, sound bank, font or other copyrighted content of
Nokia Corporation, its licensors, or any game publisher. The software in this
repository requires firmware that the user must lawfully obtain and supply. Users are solely
responsible for ensuring that they hold all rights required to possess and use any firmware,
software or content they load. Memory addresses, register descriptions and short code patterns
referenced in the source code serve solely to achieve interoperability with such
independently obtained firmware.

## 4. Trademarks

Nokia and N-Gage are trademarks or registered trademarks of Nokia Corporation. Java and J2ME are
trademarks of Oracle and/or its affiliates. MiSTer and DE10-Nano are names of their respective
projects and owners. All other trademarks are the property of their respective owners. They are
used here for identification only. This project is not affiliated with, sponsored by, or endorsed
by any of these owners.

## 5. Disclaimer of warranty and limitation of liability

THIS SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NON-INFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE, INCLUDING ANY
LOSS OF DATA OR DAMAGE TO HARDWARE. Sections 15 and 16 of the GNU General Public License apply in
full. The terms of each third-party license regarding warranty and liability apply to its
respective component.
