#!/bin/sh
# Builds and runs the host test of the Gen8 to Gen11 surface layouts (layout.cc) with ASan and UBSan
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
D=gpu/drivers/intel-gen8 O=objs/gen8-layout-test
mkdir -p $O
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -DINTEL_GEN8 -Igpu -Iuser -Iinclude -Ii2c -I. \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    $D/layout.cc gpu/core/pipe.cc $D/test/layout_test.cc -o $O/test || exit 1
exec $O/test
