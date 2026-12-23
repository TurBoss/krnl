#!/bin/sh
# Host test of the Tegra HAL platform code on the Ouya and a Tegra20 device tree: run.sh [ouya.dtb]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../../.."
out=objs/tegra-hal-test
linux=${LINUX_DIR:-$HOME/src/linux}
mkdir -p "$out"
dts=$linux/arch/arm/boot/dts/nvidia
ouya=${1:-$out/tegra30-ouya.dtb}
for b in tegra30-ouya tegra20-paz00; do
	if [ -f "$dts/$b.dts" ] && { [ "$b" != tegra30-ouya ] || [ -z "$1" ]; }; then
		clang -E -nostdinc -undef -x assembler-with-cpp -D__DTS__ -I"$dts" -I"$linux/include" "$dts/$b.dts" |
			dtc -q -I dts -O dtb -o "$out/$b.dtb"
	fi
done
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-Iinclude -Ihal hal/arm/tegra/test/platform_test.cc -o "$out/platform_test"
"$out/platform_test" "$ouya" "$out/tegra20-paz00.dtb"
