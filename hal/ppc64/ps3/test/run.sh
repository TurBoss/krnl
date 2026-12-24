#!/bin/sh
# Host test of the PS3 HAL's pure parts and the RSX driver's modes: run.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../../.."
out=objs/ps3-hal-test
mkdir -p "$out"
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-DPS3_LV1_HOST_TEST -Iinclude -Ihal -Igpu hal/ppc64/ps3/test/host_test.cc -o "$out/host_test"
"$out/host_test"
