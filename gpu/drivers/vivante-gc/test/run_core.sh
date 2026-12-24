#!/bin/sh
# Builds and runs the vivante-gc core host test on the model: run_core.sh [-v]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/vivante-gc-test
src=gpu/drivers/vivante-gc
mkdir -p $out || exit 1
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $src/hwdb.cc $src/test/core_test.cc -o $out/core_test || exit 1
exec $out/core_test "$@"
