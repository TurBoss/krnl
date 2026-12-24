#!/bin/sh
# Builds and runs the cross-check of the driver's firmware structures against the m1n1 model: run_fw_cross.sh [-v]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-fw-cross
src=gpu/drivers/apple-agx/test
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $src/fw_model.cc $src/fw_cross_test.cc -o $out/fw_cross_test || exit 1
exec $out/fw_cross_test "$@"
