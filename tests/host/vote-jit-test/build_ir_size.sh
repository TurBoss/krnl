#!/bin/sh
# Builds objs/host/bin/ir_size from the tree it sits in
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/bin
. scripts/host-rivr.sh
sed -n '/HelperIds H{};/,/const bool is64/p' gpu/core/shader/jit.cc | grep 'H\.' > objs/host/bin/helper_ids.inc
exec clang++ -std=c++20 -O1 -g -Iinclude -Iuser -Igpu -isystem rivr -isystem rivr/comp -Iobjs/host/bin -fno-sanitize=function \
    tests/host/vote-jit-test/ir_size.cc gpu/core/shader/ir.cc gpu/core/shader/interp.cc tests/host/shader-test/host_usr.cc \
    -no-pie rivr/build/librivr.a -lpthread -lm -o objs/host/bin/ir_size
