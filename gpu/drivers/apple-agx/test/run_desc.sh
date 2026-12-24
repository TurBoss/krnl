#!/bin/sh
# Builds and runs the host test of the AGX descriptor, format and layout encoders. The layout tables measured on
# Metal come from a Mesa source tarball (MESA_TARBALL, default the T2 mirror) and are read at run time only.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-desc
src=gpu/drivers/apple-agx
objs="$src/desc.cc $src/format.cc $src/layout.cc"
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
for f in $objs; do
    ${CXX:-g++} $freestanding -nostdinc++ -c $f -o $out/$(basename $f .cc)_freestanding.o || exit 1
done
if command -v clang++ >/dev/null 2>&1; then
    for f in $objs; do
        clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ -fno-pic -fno-pie -O2 \
            -fno-threadsafe-statics -fno-use-cxa-atexit -fno-c++-static-destructors $freestanding \
            -c $f -o $out/$(basename $f .cc)_aarch64.o || exit 1
    done
fi
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $objs $src/test/desc_test.cc -o $out/desc_test || exit 1
tarball=${MESA_TARBALL:-$(ls -1 "$HOME"/src/t2/download/mirror/m/mesa-[0-9]*.tar.xz 2>/dev/null | sort -V | tail -1)}
args=""
if [ -n "$tarball" ] && [ -f "$tarball" ]; then
    rm -rf $out/mesa && mkdir -p $out/mesa
    if tar -xJf "$tarball" -C $out/mesa --wildcards --strip-components=5 '*/src/asahi/layout/tests/*.txt'; then
        args="-m $out/mesa"
    fi
fi
exec $out/desc_test $args
