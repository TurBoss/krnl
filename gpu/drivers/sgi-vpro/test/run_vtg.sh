#!/bin/sh
# Builds and runs the VPro VTG host test against the Linux odyssey_vtg.c: run_vtg.sh [path of the Linux odyssey dir]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
src=${1:-$HOME/src/mesa-remeber/linux/drivers/gpu/drm/odyssey}
out=tmp/vtg
mkdir -p $out
san="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
${CC:-gcc} -std=gnu11 -O2 -Wall -DODSY_VTG_HOST $san -I"$src" -c "$src/odyssey_vtg.c" -o $out/odyssey_vtg.o || exit 1
flags="-std=c++20 -O2 -Wall -Wextra -Werror $san -Igpu -Iinclude -Iuser -I."
pids=""
for f in gpu/drivers/sgi-vpro/vpro_vtg.cc gpu/drivers/common/mode.cc gpu/drivers/sgi-vpro/test/vtg_test.cc; do
    extra=""
    case "$f" in *vtg_test.cc) extra="-DODSY_VTG_HOST -I$src" ;; esac
    ${CXX:-g++} $flags $extra -c "$f" -o $out/$(basename "$f" .cc).o &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} $san $out/odyssey_vtg.o $out/vpro_vtg.o $out/mode.o $out/vtg_test.o -o $out/vtg_test || exit 1
exec $out/vtg_test
