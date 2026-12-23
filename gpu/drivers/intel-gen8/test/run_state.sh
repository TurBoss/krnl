#!/bin/sh
# Builds and runs the host test of the Gen8 to Gen11 3D and compute command emission with ASan and UBSan
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
D=gpu/drivers/intel-gen8 C=gpu/drivers/intel-common O=objs/gen8-state-test
mkdir -p $O
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Wno-extra -DINTEL_GEN8 -Igpu -Iuser -Iinclude -Ii2c -I. \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    $D/render_state.cc $D/render_depth.cc $D/render_compute.cc $D/rcs.cc $C/render.cc $C/io.cc gpu/core/pipe.cc \
    $D/test/state_test.cc -o $O/test || exit 1
ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0} exec $O/test
