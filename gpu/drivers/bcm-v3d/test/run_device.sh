#!/bin/sh
# Builds and runs the bcm-v3d page table, identification and power sequence host tests
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../../.."
out=objs/bcm-v3d-test
mkdir -p "$out"
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude -Iuser -Igpu \
    gpu/drivers/bcm-v3d/test/device_test.cc -o "$out/device_test"
"$out/device_test"
