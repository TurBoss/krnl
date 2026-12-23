#!/bin/sh
# Builds and runs the bcm-v3d frame layout and control list host tests
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../../.."
out=objs/bcm-v3d-test
mkdir -p "$out"
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude -Iuser -Igpu \
    gpu/drivers/bcm-v3d/test/frame_test.cc gpu/drivers/bcm-v3d/cl_decode.cc gpu/drivers/bcm-v3d/tiling.cc -o "$out/frame_test"
"$out/frame_test"
