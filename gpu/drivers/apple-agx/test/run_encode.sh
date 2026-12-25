#!/bin/sh
# Builds and runs the host test of the AGX draw encoder and pipe hooks
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-encode
src=gpu/drivers/apple-agx
objs="$src/isa.cc $src/cg.cc $src/cg_ra.cc $src/desc.cc $src/format.cc $src/layout.cc $src/encode.cc $src/hooks.cc $src/gs.cc"
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
for f in $src/encode.cc $src/hooks.cc; do
    ${CXX:-g++} $freestanding -nostdinc++ -c $f -o $out/$(basename $f .cc)_freestanding.o || exit 1
done
# Same flags as USER_CXXFLAGS for ARCH=aarch64 when clang is available
if command -v clang++ >/dev/null 2>&1; then
    for f in $src/encode.cc $src/hooks.cc; do
        clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ -fno-pic -fno-pie -O2 \
            -fno-threadsafe-statics -fno-use-cxa-atexit -fno-c++-static-destructors $freestanding \
            -c $f -o $out/$(basename $f .cc)_aarch64.o || exit 1
    done
fi
${CXX:-g++} -std=c++20 -O1 -g -MD -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize=vptr \
    -fno-sanitize-recover=undefined -Iinclude -Iuser -Igpu $objs $src/test/encode_test.cc gpu/core/shader/ir.cc gpu/core/util/prim_aa.cc gpu/core/util/line_vs.cc \
    gpu/core/pipe.cc -o $out/encode_test || exit 1
exec $out/encode_test "$@"
