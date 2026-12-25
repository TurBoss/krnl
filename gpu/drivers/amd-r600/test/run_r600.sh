#!/bin/sh
# Builds and runs the host test of the AMD R600/R700 driver against its card model: run_r600.sh [rounds [seed [scene [rng]]]]
# scene, e.g. "RV730, scene 18": only that picture scene (FIXED_SCENE); rng: the FIXED_RNG it printed, to jump there
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/r600-test
mkdir -p $out
nice -n 10 sh scripts/host-rivr.sh || exit 1
flags="-std=c++20 -ffp-contract=off -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/amd-r600/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
srcs="gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc $(echo gpu/core/shader/glsl/*.cc)
      gpu/core/util/sw_pipe.cc $(echo gpu/core/util/sw_pipe_*.cc) gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc gpu/core/util/sw_2d.cc
      gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/line_vs.cc gpu/core/util/prim_aa.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc gpu/drivers/common/mode.cc
      i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc
      gpu/gpu-srv/draw2d_fs.cc gpu/gl/gl_ff_src.cc gpu/drivers/amd-r600/compile.cc gpu/drivers/amd-r600/test/r600_test.cc"
# A makefile with the header dependencies of each object, rivr's system headers included: at most 4 compiles at a time, only what changed
mk=$out/Makefile
objs=""
{
    for f in $srcs; do
        o=$out/$(echo "$f" | tr / _).o
        objs="$objs $o"
        extra=""
        case "$f" in *r600_test.cc) extra="-Wno-unused-function" ;; esac
        printf '%s: %s %s\n\t%s %s %s -MD -MP -c %s -o %s\n' "$o" "$f" "$mk" "${CXX:-g++}" "$flags" "$extra" "$f" "$o"
    done
    printf '%s/r600_test:%s rivr/build/librivr.a\n\t%s -fsanitize=address,undefined %s rivr/build/librivr.a -lpthread -o $@\n' "$out" "$objs" "${CXX:-g++}" "$objs"
    printf -- '-include %s/*.d\n' "$out"
} > $mk.new
# the objects depend on the makefile, which changes only with a compiler, flags or sources of its own
cmp -s $mk.new $mk && rm $mk.new || mv $mk.new $mk
# objects without their .d (an older script, an interrupted compile) miss the header dependencies
for o in $objs; do [ -f "$o" ] && [ ! -f "${o%.o}.d" ] && rm -f "$o"; done
nice -n 10 make -s -j4 -f $mk $out/r600_test || exit 1
[ $# -gt 2 ] && export FIXED_SCENE="$3"
[ $# -gt 3 ] && export FIXED_RNG="$4"
exec $out/r600_test "$@"
