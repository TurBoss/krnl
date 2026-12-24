#!/bin/sh
# Builds and runs the host test of the AGX spill stacks and helper program: run_scratch.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-scratch
src=gpu/drivers/apple-agx
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
${CXX:-g++} $freestanding -nostdinc++ -c $src/scratch.cc -o $out/scratch_freestanding.o || exit 1
if command -v clang++ >/dev/null 2>&1; then
    clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ -fno-pic -fno-pie -O2 \
        -fno-threadsafe-statics -fno-use-cxa-atexit -fno-c++-static-destructors $freestanding \
        -c $src/scratch.cc -o $out/scratch_aarch64.o || exit 1
fi
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $src/isa.cc $src/scratch.cc $src/test/scratch_test.cc -o $out/scratch_test || exit 1
exec $out/scratch_test "$@"
