#!/bin/sh
# Builds the rivr vertex transform host test from the tree it sits in -> objs/host/bin/tnl_jit_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/bin
. scripts/host-rivr.sh
rm -f objs/host/bin/tnl_jit_test
exec clang++ -std=c++20 -O1 -g -Wall -Wextra -ffp-contract=off -DGPU_HAVE_RIVR_JIT=1 -Iinclude -Iuser -Igpu -isystem rivr -isystem rivr/comp \
    -fsanitize=undefined,bounds -fno-sanitize=function -fsanitize-trap=all \
    gpu/drivers/common/test/tnl_jit_test.cc -no-pie rivr/build/librivr.a -lpthread -lm -o objs/host/bin/tnl_jit_test
