#!/bin/sh
# Builds and runs the host test of the Vivante GC shader compiler against the instruction simulator: run_cg.sh [-v] [modules]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/vivante-gc-test
src=gpu/drivers/vivante-gc
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
for f in cg tex; do ${CXX:-g++} $freestanding -nostdinc++ -c $src/$f.cc -o $out/${f}_freestanding.o || exit 1; done
# Same flags as USER_CXXFLAGS for ARCH=aarch64 when clang is available
if command -v clang++ >/dev/null 2>&1; then
    clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ -fno-pic -fno-pie -O2 \
        -fno-threadsafe-statics -fno-use-cxa-atexit -fno-c++-static-destructors $freestanding \
        -c $src/cg.cc -o $out/cg_aarch64.o && clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ \
        -fno-pic -fno-pie -O2 $freestanding -c $src/tex.cc -o $out/tex_aarch64.o || exit 1
fi
. scripts/host-rivr.sh
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu -isystem rivr -isystem rivr/comp $src/cg.cc $src/tex.cc $src/hwdb.cc $src/test/cg_test.cc \
    gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc rivr/build/librivr.a -lpthread \
    -o $out/cg_test || exit 1
exec $out/cg_test "$@"
