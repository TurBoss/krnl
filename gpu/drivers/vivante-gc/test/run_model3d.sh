#!/bin/sh
# Builds and runs the host test of the Vivante GC 3D pipe model: run_model3d.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/vivante-gc-test
src=gpu/drivers/vivante-gc
mkdir -p $out || exit 1
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $src/cg.cc $src/tex.cc $src/hwdb.cc $src/test/model3d_test.cc gpu/core/shader/ir.cc -o $out/model3d_test || exit 1
exec $out/model3d_test "$@"
