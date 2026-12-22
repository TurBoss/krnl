#!/bin/bash
# Builds and runs the host test of the IMPACT driver: run_impact.sh [scenes per card [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/impact-test
[ -f rivr/build/librivr.a ] || make -C rivr -j3 build/librivr.a || exit 1
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/sgi-impact/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
# at most 3 compilers (loaded build machine); an object is rebuilt when it is older than its source or a header it read
jobs=${JOBS:-3}
stale() {
    [ -f "$1" ] && [ -f "${1%.o}.d" ] || return 0
    for dep in $(sed -e 's/^[^:]*://' -e 's/\\$//' "${1%.o}.d"); do [ "$dep" -nt "$1" ] && return 0; done
    return 1
}
objs="" n=0
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/sw_rast.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc \
         gpu/drivers/common/mode.cc gpu/drivers/common/agp.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/sgi-impact/test/impact_test.cc; do
    o=objs/impact-test/$(echo "$f" | tr / _).o
    objs="$objs $o"
    stale "$o" || continue
    extra=""
    case "$f" in *impact_test.cc) extra="-Wno-unused-function" ;; esac
    ${CXX:-g++} $flags $extra -MMD -c "$f" -o "$o" &
    n=$((n + 1))
    if [ $n -ge "$jobs" ]; then wait -n 2>/dev/null || { wait; exit 1; }; n=$((n - 1)); fi
done
while [ $n -gt 0 ]; do wait -n || exit 1; n=$((n - 1)); done
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o objs/impact-test/impact_test || exit 1
exec objs/impact-test/impact_test "$@"
