#!/bin/sh
# Builds the JIT vote host test from the tree it sits in -> objs/host/bin/vote_jit_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/bin
. scripts/host-rivr.sh
rm -f objs/host/bin/vote_jit_test
exec clang++ -std=c++20 -O1 -g -Wall -Wextra -Iinclude -Iuser -Igpu -isystem rivr -isystem rivr/comp \
    -fsanitize=undefined,bounds -fno-sanitize=function -fsanitize-trap=all \
    tests/host/vote-jit-test/vote_jit_test.cc gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc tests/host/shader-test/host_usr.cc \
    -no-pie rivr/build/librivr.a -lpthread -lm -o objs/host/bin/vote_jit_test
