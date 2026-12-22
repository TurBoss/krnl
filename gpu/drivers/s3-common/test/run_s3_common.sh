#!/bin/sh
# Builds and runs the host test of the S3 shared code
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/s3-common-test
${CXX:-g++} -std=c++20 -O2 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -Igpu -Ii2c -Iinclude -Iuser \
    gpu/drivers/s3-common/test/s3_common_test.cc gpu/drivers/common/mode.cc i2c/core/core.cc i2c/core/algo_bit.cc \
    -o objs/s3-common-test/s3_common_test || exit 1
exec objs/s3-common-test/s3_common_test "$@"
