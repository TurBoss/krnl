#!/bin/sh
# Builds and runs the host test of the Intel i740 driver: run_i740.sh [blitter rounds per depth [seed [3D pictures]]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
O=objs/i740-test
mkdir -p $O
. scripts/host-rivr.sh
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/intel-i740/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs="" pids="" n=0
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc gpu/drivers/common/agp.cc \
         gpu/drivers/common/mode.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/intel-i740/test/i740_test.cc; do
    o=$O/$(echo "$f" | tr / _).o
    objs="$objs $o"
    extra=""
    case "$f" in *i740_test.cc) extra="-Wno-unused-function" ;; esac
    deps="include gpu/core gpu/drivers/common gpu/gpu-srv" # the driver's files only for the test itself
    case "$f" in *i740_test.cc) deps="$deps gpu/drivers/intel-i740" ;; esac
    if [ ! -e "$o" ] || [ -n "$(find "$f" $deps -newer "$o" -name '*.[ch]*' 2>/dev/null | head -1)" ]; then
        nice ${CXX:-g++} $flags $extra -c "$f" -o "$o" &
        pids="$pids $!" n=$((n + 1))
    fi
    if [ $n -ge 4 ]; then
        for p in $pids; do wait "$p" || exit 1; done
        pids="" n=0
    fi
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o $O/i740_test || exit 1
exec $O/i740_test "$@"
