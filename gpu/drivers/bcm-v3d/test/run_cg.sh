#!/bin/sh
# Builds and runs the host test of the V3D shader compiler against the QPU simulator: run_cg.sh [-v]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/bcm-v3d-cg
src=gpu/drivers/bcm-v3d
cg="$src/cg_isel.cc $src/cg_ra.cc $src/cg_sched.cc"
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
for f in $cg; do
    ${CXX:-g++} $freestanding -nostdinc++ -c $f -o $out/$(basename $f .cc)_freestanding.o || exit 1
done
# Same flags as USER_CXXFLAGS for ARCH=aarch64 when clang is available
if command -v clang++ >/dev/null 2>&1; then
    for f in $cg; do
        clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ -fno-pic -fno-pie -O2 \
            -fno-threadsafe-statics -fno-use-cxa-atexit -fno-c++-static-destructors $freestanding \
            -c $f -o $out/$(basename $f .cc)_aarch64.o || exit 1
    done
fi
. scripts/host-rivr.sh
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu -isystem rivr -isystem rivr/comp $cg $src/qpu.cc $src/test/cg_test.cc \
    gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc rivr/build/librivr.a -lpthread \
    -o $out/cg_test || exit 1
# the shared interpreter's JIT target stays allocated (rivr targetX86_64)
printf 'leak:targetX86_64\n' > $out/lsan.supp
LSAN_OPTIONS=suppressions=$PWD/$out/lsan.supp exec $out/cg_test "$@"
