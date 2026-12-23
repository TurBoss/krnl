#!/bin/sh
# Builds and runs the host test of the Tegra driver core (power, SMMU/GART, host1x, gr2d) against the register model
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../../.."
out=objs/nvidia-tegra-test
src=gpu/drivers/nvidia-tegra
mkdir -p "$out"
core="$src/soc.cc $src/mmu.cc $src/host1x.cc $src/device.cc $src/gr2d.cc"
# The driver files as freestanding code, then the host test with sanitizers
for f in $core; do
    ${CXX:-g++} -std=c++20 -ffreestanding -fno-exceptions -fno-rtti -nostdinc++ -Wall -Wextra -Werror -Iinclude -Iuser -Igpu \
        -c "$f" -o "$out/$(basename "$f" .cc).o"
done
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $core $src/test/core_test.cc -o "$out/core_test"
exec "$out/core_test"
