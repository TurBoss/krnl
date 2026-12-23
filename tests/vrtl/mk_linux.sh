#!/usr/bin/env bash
# Builds the 32-bit Linux guest of scripts/test-vrtl.py: mk_linux.sh LINUX-SOURCE OBJECT-DIR
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

set -euo pipefail
[[ $# == 2 ]] || { echo "usage: $0 LINUX-SOURCE OBJECT-DIR" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$2"
src=$(cd "$1" && pwd) obj=$(cd "$2" && pwd)
nolibc=$src/tools/include/nolibc

"${CC:-gcc}" -m32 -march=i486 -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables \
    -include "$nolibc/nolibc.h" -I"$nolibc" -I"$src/usr/include" -o "$obj/guest-init" "$here/init.c" -lgcc
cat > "$obj/initramfs.list" <<EOF
dir /dev 755 0 0
nod /dev/console 600 0 0 c 5 1
file /init $obj/guest-init 755 0 0
EOF
cat > "$obj/vrtl.config" <<EOF
CONFIG_M686=y
CONFIG_KERNEL_GZIP=y
CONFIG_PRINTK=y
CONFIG_EARLY_PRINTK=y
CONFIG_TTY=y
CONFIG_SERIAL_8250=y
CONFIG_SERIAL_8250_CONSOLE=y
CONFIG_BLK_DEV_INITRD=y
CONFIG_INITRAMFS_SOURCE="$obj/initramfs.list"
CONFIG_BINFMT_ELF=y
CONFIG_POSIX_TIMERS=y
CONFIG_HIGH_RES_TIMERS=y
CONFIG_NO_HZ_IDLE=y
EOF
make=(make -s -C "$src" O="$obj" ARCH=i386)
"${make[@]}" tinyconfig
cat "$obj/vrtl.config" >> "$obj/.config"
"${make[@]}" olddefconfig 2>&1 | { grep -v 'override: reassigning' || true; }
"${make[@]}" -j"$(nproc)" bzImage
ls -l "$obj/arch/x86/boot/bzImage"
