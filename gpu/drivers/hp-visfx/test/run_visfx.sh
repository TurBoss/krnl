#!/bin/sh
# Builds and runs the host test of the VISUALIZE-FX driver: run_visfx.sh [rounds [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/visfx-test
[ -f rivr/build/librivr.a ] || make -C rivr -j3 build/librivr.a || exit 1
export VISFX_FLAGS="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/hp-visfx/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
srcs="gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc $(ls gpu/core/shader/glsl/*.cc) gpu/core/util/sw_pipe.cc $(ls gpu/core/util/sw_pipe_*.cc) gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc
      gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/sw_rast.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc
      gpu/drivers/common/mode.cc gpu/drivers/common/agp.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc
      gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc gpu/drivers/hp-visfx/test/visfx_test.cc"
objs=""
for f in $srcs; do objs="$objs objs/visfx-test/$(echo "$f" | tr / _).o"; done
# the shared sources again when they or a header changed, the driver and its test on every run
echo $srcs | tr ' ' '\n' | xargs -P "${JOBS:-3}" -I{} sh -c '
    o=objs/visfx-test/$(echo "{}" | tr / _).o
    case "{}" in *visfx_test.cc) ;; *) [ "$o" -nt "{}" ] && [ -z "$(find gpu include user/common i2c -name "*.h" -not -path "*/hp-visfx/*" -newer "$o" | head -1)" ] && exit 0 ;; esac
    ${CXX:-g++} $VISFX_FLAGS -Wno-unused-function -c "{}" -o "$o"' || exit 1
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o objs/visfx-test/visfx_test || exit 1
exec objs/visfx-test/visfx_test "$@"
