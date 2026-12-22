#!/bin/sh
# Builds and runs the host test of the Rage 128 driver: run_r128.sh [scenes per card [seed]]
# R128_NOTES=1 lists the notes of missing modes, R128_TRACE="Rage 128 Pro, scene 3" traces one scene, R128_PIX=x,y one pixel of it
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/r128-test
. scripts/host-rivr.sh
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/ati-rage128/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs="" pids=""
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/sw_rast.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc \
         gpu/drivers/common/mode.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/ati-rage128/test/r128_test.cc; do
    o=objs/r128-test/$(echo "$f" | tr / _).o
    objs="$objs $o"
    extra=""
    case "$f" in *r128_test.cc) extra="-Wno-unused-function" ;; esac
    ${CXX:-g++} $flags $extra -c "$f" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o objs/r128-test/r128_test || exit 1
exec objs/r128-test/r128_test "$@"
