#!/bin/sh
# Builds and runs the host self-check of the AGX firmware structure model transcribed from m1n1: run_fw_model.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-fw-model
src=gpu/drivers/apple-agx/test
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $src/fw_model.cc $src/fw_model_test.cc -o $out/fw_model_test || exit 1
exec $out/fw_model_test "$@"
