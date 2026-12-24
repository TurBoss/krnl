#!/bin/sh
# Builds and runs the host test of the AGX geometry shader lowering
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-gs
src=gpu/drivers/apple-agx
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
${CXX:-g++} -std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu -nostdinc++ \
    -c $src/gs.cc -o $out/gs_freestanding.o || exit 1
. scripts/host-rivr.sh
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu -isystem rivr -isystem rivr/comp $src/gs.cc $src/test/gs_test.cc \
    gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc rivr/build/librivr.a -lpthread \
    -o $out/gs_test || exit 1
exec $out/gs_test "$@"
