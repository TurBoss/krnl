#!/bin/sh
# Builds and runs the host test of software 2D composition
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
O=objs/sw2d-test
mkdir -p $O
[ -f rivr/build/librivr.a ] || make -C rivr -j4 build/librivr.a || exit 1
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -fno-rtti -Iinclude -Iuser -Igpu -I. -isystem rivr -isystem rivr/comp \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined gpu/core/util/test/sw2d_test.cc gpu/core/util/sw_2d.cc \
    gpu/core/util/sw_2d_jit.cc rivr/build/librivr.a -lpthread -o $O/test || exit 1
ASAN_OPTIONS="detect_leaks=0 ${ASAN_OPTIONS}" exec $O/test # rivr targetByName() Targets are not freed
