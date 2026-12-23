#!/bin/sh
# Builds and runs the bcm-v3d texture, sampler, format and record host tests
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../../.."
out=objs/bcm-v3d-test
mkdir -p "$out"
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude -Iuser -Igpu \
    gpu/drivers/bcm-v3d/test/tex_test.cc gpu/drivers/bcm-v3d/texture.cc gpu/drivers/bcm-v3d/tiling.cc gpu/core/pipe.cc \
    -o "$out/tex_test"
"$out/tex_test"
