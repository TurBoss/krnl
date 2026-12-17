#!/bin/sh
# Builds and runs the host test of engines that lock up: run_lost.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
D=gpu/drivers/intel-gen6 T=$D/test O=objs/gen6-lost
mkdir -p $O
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -DINTEL_GEN6 -I$T/shadow -Iinclude -Iuser -Igpu -Ii2c -I. \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    $D/ring.cc $D/gt.cc $D/blt.cc $D/tiles.cc $D/gtt.cc gpu/drivers/intel-common/render.cc gpu/core/pipe.cc $T/lost_test.cc -o $O/test || exit 1
exec $O/test
