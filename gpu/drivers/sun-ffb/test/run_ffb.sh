#!/bin/sh
# Builds and runs the host test of the Sun FFB/AFB driver: run_ffb.sh [scenes per board [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/ffb-test
make -s -C rivr -j3 build/librivr.a || exit 1 # also when the rivr pin moved
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/sun-ffb/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
# the shared objects again when a source or header under them changed since the last build
stamp=objs/ffb-test/.stamp
fresh=1
[ -f "$stamp" ] && [ -z "$(find gpu/core gpu/gpu-srv gpu/drivers/common i2c include user/common -newer "$stamp" -name '*.[ch]*' -print -quit)" ] || fresh=0
objs="" pids=""
for f in gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc gpu/core/util/sw_pipe.cc gpu/core/util/sw_pipe_*.cc gpu/core/util/sw_tess.cc gpu/core/util/sw_tex.cc \
         gpu/core/util/sw_2d.cc gpu/core/util/sw_2d_jit.cc gpu/core/util/sw_compute.cc gpu/core/util/sw_rast.cc gpu/core/pipe.cc gpu/drivers/common/tnl.cc \
         gpu/drivers/common/mode.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/gpu-srv/pipe_srv.cc gpu/gpu-srv/sw_backend.cc gpu/gpu-srv/draw2d.cc gpu/gpu-srv/draw2d_fs.cc \
         gpu/drivers/sun-ffb/test/ffb_test.cc; do
    o=objs/ffb-test/$(echo "$f" | tr / _).o
    objs="$objs $o"
    extra=""
    case "$f" in *ffb_test.cc) extra="-Wno-unused-function" ;; esac
    if [ "$fresh" = 0 ] || [ ! -f "$o" ] || [ "$extra" ]; then
        ${CXX:-g++} $flags $extra -c "$f" -o "$o" &
        pids="$pids $!"
        if [ $(echo $pids | wc -w) -ge "${JOBS:-3}" ]; then # a busy machine: a few compilers at a time
            wait $(echo $pids | cut -d' ' -f1) || exit 1
            pids=$(echo $pids | awk '{$1=""; print}')
        fi
    fi
done
for p in $pids; do wait "$p" || exit 1; done
touch "$stamp"
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o objs/ffb-test/ffb_test || exit 1
exec objs/ffb-test/ffb_test "$@"
