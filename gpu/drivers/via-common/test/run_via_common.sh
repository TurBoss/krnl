#!/bin/sh
# Builds and runs the host test of via-common against via-chrome9's display code
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/via-common-test
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Iinclude -Iuser -Igpu -Ii2c -I. -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
${CXX:-g++} $flags -Wno-unused-function gpu/drivers/via-common/test/via_common_test.cc gpu/drivers/common/mode.cc i2c/core/algo_bit.cc i2c/core/core.cc \
    -o objs/via-common-test/via_common_test || exit 1
exec objs/via-common-test/via_common_test "$@"
