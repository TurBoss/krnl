#!/bin/sh
# Builds and runs the host test of the Verite driver: run_verite.sh [rounds [seed]] or run_verite.sh --dump words.txt
# VERITE_UC: the GL microcode v2000gl.uc, else the first of the firmware directories and mesa-remeber that has it
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/verite-test
[ -f rivr/build/librivr.a ] || make -C rivr -j4 build/librivr.a || exit 1
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/rendition-verite/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs="" pids=""
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/sw_rast.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc \
         gpu/drivers/common/mode.cc gpu/drivers/common/agp.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/rendition-verite/test/verite_test.cc; do
    o=objs/verite-test/$(echo "$f" | tr / _).o
    objs="$objs $o"
    extra=""
    case "$f" in *verite_test.cc) extra="-Wno-unused-function" ;; esac
    ${CXX:-g++} $flags $extra -c "$f" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o objs/verite-test/verite_test || exit 1
if [ -z "$VERITE_UC" ]; then
    for f in /nfs/firmware/rendition/v2000gl.uc /lib/firmware/rendition/v2000gl.uc "$HOME/src/mesa-remeber/docs/rendition/v2000gl.uc"; do
        [ -f "$f" ] && { VERITE_UC=$f; export VERITE_UC; break; }
    done
fi
exec objs/verite-test/verite_test "$@"
