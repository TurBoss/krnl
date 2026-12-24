#!/bin/sh
# Builds and runs the host test of the R300 to R500 fixed-function hooks: run_r300.sh [scenes per card [seed [env rounds]]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/r300-test
mkdir -p $out
. scripts/host-rivr.sh
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/amd-r300/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
# an object is current when it is newer than every file of its dependency list
stale() {
    [ -f "$1" ] && [ -f "$1.d" ] || return 0
    for dep in $(sed -e 's/^[^:]*://' -e 's/\\$//' "$1.d"); do [ "$dep" -nt "$1" ] && return 0; done
    return 1
}
objs="" pids="" n=0
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/pipe.cc gpu/core/util/fallback_geom.cc gpu/core/shader/webs.cc gpu/drivers/common/tnl.cc \
         gpu/drivers/common/mode.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/amd-r300/test/r300_test.cc; do
    o=$out/$(echo "$f" | tr / _).o
    objs="$objs $o"
    stale "$o" || continue
    extra=""
    case "$f" in *r300_test.cc) extra="-Wno-unused-function" ;; esac
    # the object takes the time the compile started: a source edited meanwhile is newer and builds again
    touch "$o.stamp"
    (nice ${CXX:-g++} $flags $extra -MD -MF "$o.d" -c "$f" -o "$o" && touch -r "$o.stamp" "$o"; r=$?; rm -f "$o.stamp"; exit $r) &
    pids="$pids $!" n=$((n + 1))
    if [ $n -ge 4 ]; then
        for p in $pids; do wait "$p" || exit 1; done
        pids="" n=0
    fi
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o $out/r300_test || exit 1
exec $out/r300_test "$@"
