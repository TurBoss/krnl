#!/bin/sh
# Builds and runs the bcm-v3d draw path host test; STUB=1 uses programs of a stand-in compiler
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../../.."
out=objs/bcm-v3d-test
mkdir -p "$out"
v=gpu/drivers/bcm-v3d
if [ "${STUB:-0}" = 1 ]; then cg="-DDRAW_TEST_STUB_COMPILER"; else cg="$(ls $v/cg_*.cc)"; fi
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -DKRNL_HOST_TEST -Iinclude -isystem user -Igpu \
    $v/test/draw_test.cc $v/pipe.cc $v/draw.cc $v/clear.cc $v/blit.cc $v/query.cc $v/batch.cc $v/arena.cc $v/state.cc $v/texture.cc $v/tiling.cc $v/cl_decode.cc $v/qpu.cc \
    gpu/core/pipe.cc gpu/core/shader/ir.cc $cg -o "$out/draw_test"
"$out/draw_test"
