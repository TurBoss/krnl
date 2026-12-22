#!/bin/sh
# Builds and runs the host test of the VPro driver: run_vpro.sh [rounds [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/vpro-test
mkdir -p $out
[ -f rivr/build/librivr.a ] || make -C rivr -j3 librivr || exit 1
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/sgi-vpro/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs="" pids="" shared=1
# the shared sources are rebuilt when anything they include changed since the last build
[ -f $out/stamp ] && [ -z "$(find gpu/core gpu/drivers/common gpu/drivers/fb_drv.h gpu/gpu-srv include user/common user/libusr i2c rivr/build/librivr.a -newer $out/stamp -print -quit)" ] && shared=0
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/sw_rast.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc \
         gpu/drivers/common/mode.cc gpu/drivers/common/agp.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/sgi-vpro/vpro_vtg.cc gpu/drivers/sgi-vpro/test/vpro_test.cc; do
    o=$out/$(echo "$f" | tr / _).o
    objs="$objs $o"
    extra=""
    case "$f" in *vpro_test.cc) extra="-Wno-unused-function" ;; esac
    case "$f" in gpu/drivers/sgi-vpro/*) ;; *) [ $shared = 0 ] && [ -f "$o" ] && continue ;; esac
    ${CXX:-g++} $flags $extra -c "$f" -o "$o" &
    pids="$pids $!"
    [ $(echo $pids | wc -w) -ge 3 ] && { for p in $pids; do wait "$p" || exit 1; done; pids=""; }
done
for p in $pids; do wait "$p" || exit 1; done
touch $out/stamp
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o $out/vpro_test || exit 1
exec $out/vpro_test "$@"
