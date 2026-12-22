#!/bin/sh
# Builds and runs the host test of the SiS 300 and 6326 driver: run_sis300.sh [scenes per card [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/sis300-test
[ -f rivr/build/librivr.a ] || make -C rivr -j4 build/librivr.a || exit 1
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/sis-300/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs="" pids=""
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/sw_rast.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc \
         gpu/drivers/common/mode.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/sis-common/sis.cc gpu/drivers/sis-300/test/sis300_test.cc; do
    o=objs/sis300-test/$(echo "$f" | tr / _).o
    objs="$objs $o"
    extra=""
    case "$f" in *sis300_test.cc) extra="-Wno-unused-function" ;; esac
    # objects newer than all their sources and headers stay
    if [ -f "$o" ] && [ -f "${o%.o}.d" ] && [ -z "$(find $(sed -e 's/^[^:]*://' -e 's/\\$//' "${o%.o}.d") -newer "$o" 2>/dev/null | head -1)" ]; then continue; fi
    ${CXX:-g++} $flags $extra -MMD -c "$f" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o objs/sis300-test/sis300_test || exit 1
exec objs/sis300-test/sis300_test "$@"
