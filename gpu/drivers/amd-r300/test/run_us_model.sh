#!/bin/sh
# Builds and runs the self-test of the R300 to R500 fragment shader model: run_us_model.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/r300-test
mkdir -p $out
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu -I. -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
nice ${CXX:-g++} $flags gpu/drivers/amd-r300/test/us_model_test.cc -o $out/us_model_test || exit 1
exec $out/us_model_test "$@"
