#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build the core: fpga/output_files/6230i.rbf. Quartus Prime Lite 17.0 (QUARTUS env: its bin64 folder).
set -e
cd "$(dirname "$0")"
Q="${QUARTUS:?set it to the bin64 folder of Quartus}"
before=$(git status --porcelain -- . 2>/dev/null || true)
"$Q/quartus_sh.exe" --flow compile 6230i
# Quartus leaves the core's old date when nothing in it changed: hps/release.sh would call it outdated.
touch output_files/6230i.rbf
ls -l output_files/6230i.rbf
# Quartus must leave the tracked project files as they were
if [ "$(git status --porcelain -- . 2>/dev/null || true)" != "$before" ]; then
	echo "warning: the build changed tracked files:"; git status --short -- .
fi
