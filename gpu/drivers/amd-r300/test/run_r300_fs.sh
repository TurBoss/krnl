#!/bin/sh
# Builds and runs the host test of the R300 to R500 fragment shader compiler: run_r300_fs.sh [rounds [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/r300-fs-test
mkdir -p $out
. scripts/host-rivr.sh
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/amd-r300/test/shadow -Iinclude -Iuser -Igpu -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
stale() {
    [ -f "$1" ] && [ -f "$1.d" ] || return 0
    for dep in $(sed -e 's/^[^:]*://' -e 's/\\$//' "$1.d"); do [ "$dep" -nt "$1" ] && return 0; done
    return 1
}
objs="" pids="" n=0
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/drivers/amd-r300/r300_us.cc gpu/drivers/amd-r300/r300_fs.cc \
         gpu/drivers/amd-r300/test/r300_fs_test.cc; do
    o=$out/$(echo "$f" | tr / _).o
    objs="$objs $o"
    stale "$o" || continue
    nice ${CXX:-g++} $flags -MD -MF "$o.d" -c "$f" -o "$o" &
    pids="$pids $!" n=$((n + 1))
    if [ $n -ge 4 ]; then
        for p in $pids; do wait "$p" || exit 1; done
        pids="" n=0
    fi
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o $out/r300_fs_test || exit 1
exec $out/r300_fs_test "$@"
