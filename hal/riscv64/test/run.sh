#!/bin/sh
# Device tree test of the RISC-V boards, needs dtc and qemu-system-riscv64
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../.."
out=build/riscv64-test
mkdir -p "$out"
dts=hal/riscv64/visionfive2/dts
clang -E -nostdinc -undef -x assembler-with-cpp -I$dts -I$dts/include $dts/visionfive2.dts |
	dtc -q -I dts -O dtb -o "$out/visionfive2.dtb"
qemu-system-riscv64 -machine virt,dumpdtb="$out/virt.dtb" -smp 4 -m 3072 -display none 2>/dev/null
{
	echo '/dts-v1/; /memreserve/ 0x90000000 0x10000;'
	dtc -q -I dtb -O dts "$out/virt.dtb" | sed '/^\/dts-v1\//d'
	echo '/ { reserved-memory { #address-cells = <2>; #size-cells = <2>; ranges;'
	i=0
	while [ $i -lt 40 ]; do
		printf 'r%d@%x { reg = <0 0x%x 0 0x10000>; };\n' $i $((0xa0000000 + i * 0x200000)) $((0xa0000000 + i * 0x200000))
		i=$((i + 1))
	done
	echo '}; };'
} | dtc -q -I dts -O dtb -o "$out/reserved.dtb"
${HOSTCXX:-clang++} -std=c++20 -Wall -Wextra -Werror -Iinclude hal/riscv64/test/platform_test.cc -o "$out/platform_test"
"$out/platform_test" "$out/visionfive2.dtb" "$out/virt.dtb" "$out/reserved.dtb"
