#!/bin/sh
# Builds and runs the host test of the V3D QPU encoder/decoder: run_qpu.sh [random words per version]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/bcm-v3d-qpu
src=gpu/drivers/bcm-v3d
mkdir -p $out
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
${CXX:-g++} $freestanding -c $src/qpu.cc -o $out/qpu_freestanding.o || exit 1
# Same flags as USER_CXXFLAGS for ARCH=aarch64 when clang is available
if command -v clang++ >/dev/null 2>&1; then
    clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ -fno-pic -fno-pie -O2 \
        -fno-threadsafe-statics -fno-use-cxa-atexit -fno-c++-static-destructors $freestanding \
        -c $src/qpu.cc -o $out/qpu_aarch64.o || exit 1
fi
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $src/qpu.cc $src/test/qpu_test.cc -o $out/qpu_test || exit 1
exec $out/qpu_test "$@"
