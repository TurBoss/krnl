#!/bin/sh
# Builds and runs the host test of the Tegra fragment compiler: run_fp.sh [oracle dir with fs/ and out/]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/nvidia-tegra-fp
d=gpu/drivers/nvidia-tegra
fp=$(ls $d/fp/*.cc 2>/dev/null | tr '\n' ' ')
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
# the compiler is freestanding: USER_CXXFLAGS of ARCH=arm and ARCH=x86_64 (Makefile)
free="-ffreestanding -fno-pic -fno-pie -Wall -Wextra -Werror -std=c++20 -O2 -fno-exceptions -fno-rtti -fno-threadsafe-statics
      -fno-use-cxa-atexit -fno-c++-static-destructors -nostdinc++ -Iinclude -Iuser -Igpu"
if command -v clang++ > /dev/null 2>&1; then
    for f in $fp; do
        b=$(basename $f .cc)
        clang++ --target=arm-unknown-none-eabi -march=armv6k -marm -mfpu=vfp -mfloat-abi=softfp -mtp=cp15 $free \
            -c $f -o $out/${b}_arm.o || exit 1
        clang++ --target=x86_64-unknown-none-elf -mno-red-zone -mcmodel=large $free -c $f -o $out/${b}_x86_64.o || exit 1
    done
else
    echo "run_fp.sh: no clang++, freestanding cross checks skipped"
fi
. scripts/host-objs.sh
. scripts/host-rivr.sh
# no contraction: the model rounds every float operation as the hardware does
export FP_FLAGS="-std=c++20 -O1 -g -Wall -Wextra -Werror -ffp-contract=off -fno-rtti -fsanitize=address,undefined -fno-sanitize=vptr
      -fno-sanitize-recover=undefined -Iinclude -Iuser -Igpu -I. -isystem rivr -isystem rivr/comp"
srcs="gpu/core/pipe.cc gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc
      $(ls gpu/core/shader/glsl/*.cc | tr '\n' ' ') $fp $d/test/fp_test.cc"
obj() { echo "$out/$(echo "$1" | tr / _).o"; }
for f in $srcs; do host_stale "$(obj "$f")" && echo "$f"; done | xargs -r -P "${JOBS:-6}" -I{} sh -c '
    ${CXX:-g++} $FP_FLAGS -MD -c "{}" -o '"$out"'/$(echo "{}" | tr / _).o' || exit 1
objs=""
for f in $srcs; do objs="$objs $(obj "$f")"; done
rm -f $out/fp_test
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o $out/fp_test || exit 1
# rivr targets and the glsl prelude cache live as long as the process
export ASAN_OPTIONS="detect_leaks=0 ${ASAN_OPTIONS}"
oracle=${1:-${FP_ORACLE:-../arm/tmp/oracle}}
exec $out/fp_test "$oracle"
