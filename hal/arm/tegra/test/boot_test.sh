#!/bin/sh
# Boot path of the Tegra image on QEMU vexpress-a9 (Cortex-A9, RAM at 0x60000000): zImage header, self-relocation,
# appended/r2 device tree and ATAG staging up to hal_main. Usage: boot_test.sh [dtb]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
b=build/arm-tegra
out=objs/tegra-boot-test
dtb=${1:-objs/tegra-hal-test/tegra30-ouya.dtb}
mkdir -p "$out"
[ -f "$b/krnl.zImage" ] && [ -f "$dtb" ] || { echo "FAIL: need $b/krnl.zImage and $dtb"; exit 1; }
cat "$b/krnl.zImage" "$dtb" > "$out/krnl-dtb.zImage"
nm() { llvm-nm "$b/krnl.elf" | awk -v s="$1" '$3 == s { print $1 }'; }
hal_main=$(nm hal_main)
total=$((0x$(nm _total_size)))
size=$(stat -c %s "$b/krnl.zImage")
pass=0 fail=0
check() {
	if [ "$2" = "$3" ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1: $2, expected $3"; fi
}
check "image size = _image_size" "$size" "$((0x$(nm _image_size)))"
check "zImage magic" "$(od -An -tx4 -j36 -N4 "$b/krnl.zImage" | tr -d ' ')" 016f2818
check "zImage end" "$(od -An -tu4 -j44 -N4 "$b/krnl.zImage" | tr -d ' ')" "$size"
le_word() { od -An -tx4 -j"$2" -N4 "$1" | tr -d ' '; }

# run <name> <dtb as passed> <qemu args...>: registers at hal_main entry and the staged blob
run() {
	name=$1
	pdtb=$2
	shift 2
	dtb_bytes=$(stat -c %s "$pdtb")
	first=$(le_word "$pdtb" 0)
	last=$(le_word "$pdtb" $((dtb_bytes - 4)))
	log=$out/$name.log
	rm -f "$log"
	f=$(printf '0x%x' $(( (0x60100000 + total + 7) & ~7 )))
	{ sleep 4; echo "xp /1wx $f"; echo "xp /1wx $(printf '0x%x' $((f + dtb_bytes - 4)))"; echo quit; } |
		timeout 30 qemu-system-arm -M vexpress-a9 -m 512 -display none -serial null -monitor stdio \
			-d cpu,nochain -dfilter "0x$hal_main+0x4" -D "$log" "$@" > "$out/$name.mon" 2>&1
	reg() { grep -m1 -o "R0$1=[0-9a-f]*" "$log" | cut -d= -f2; }
	echo "$name: r0=$(reg 0) r1=$(reg 1) r2=$(reg 2) r3=$(reg 3)"
	check "$name reaches hal_main" "$(grep -c "R15=$hal_main" "$log" 2>/dev/null | head -1)" 1
	check "$name RAM base" "$(reg 1)" 60000000
	if [ "$name" = atags ]; then
		check "$name blob kind" "$(reg 2)" 00000002
		check "$name blob at F" "$(reg 0)" "$(printf '%08x' "$f")"
		return
	fi
	check "$name blob kind FDT" "$(reg 2)" 00000001
	check "$name blob at F" "$(reg 0)" "$(printf '%08x' "$f")"
	check "$name FDT first word" "$(grep -A1 "xp /1wx $f" "$out/$name.mon" | grep -o ': 0x[0-9a-f]*' | head -1 | cut -c5-)" "$first"
	check "$name FDT last word" "$(grep -A1 "xp /1wx $(printf '0x%x' $((f + dtb_bytes - 4)))" "$out/$name.mon" | grep -o ': 0x[0-9a-f]*' | head -1 | cut -c5-)" "$last"
}
# Loaded below D (QEMU at 0x60010000): moves up over itself, appended DTB
run appended-low "$dtb" -kernel "$out/krnl-dtb.zImage"
# Loaded 16 MiB above RAM base, 22 MiB image: the move overwrites the loaded code (trampoline)
run appended-high "$dtb" -device loader,file="$out/krnl-dtb.zImage",addr=0x61000000,cpu-num=0
# Device tree in r2, as QEMU edits it (chosen, memory)
qemu-system-arm -M vexpress-a9,dumpdtb="$out/r2.dtb" -m 512 -display none -kernel "$b/krnl.zImage" -dtb "$dtb" > /dev/null 2>&1
run r2 "$out/r2.dtb" -kernel "$b/krnl.zImage" -dtb "$dtb"
# QEMU passes ATAGs without -dtb
run atags "$dtb" -kernel "$b/krnl.zImage"
echo "$([ $fail = 0 ] && echo PASS || echo FAIL): $((pass + fail)) checks, $fail failed"
[ $fail = 0 ]
