#!/bin/sh
# Builds and runs the host tests of the command packers and the PLL dividers: each test/gx_*_test.cc and pll_test.cc
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
T=gpu/drivers/intel-gen8/test O=objs/gen8-test
mkdir -p $O
rc=0
for t in $T/gx_*_test.cc $T/pll_test.cc; do
    n=$(basename "$t" .cc)
    ${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -Igpu -I. -fsanitize=address,undefined -fno-sanitize-recover=undefined \
        "$t" -o $O/$n || { rc=1; continue; }
    $O/$n || rc=1
done
exit $rc
