#!/usr/bin/env bash
# Builds a Linux guest of scripts/test-vrtl.py: mk_linux.sh LINUX-SOURCE OBJECT-DIR [i386|x86_64]
# i386 is a small one for one CPU with its /init built in; x86_64 has what containers need, and /init in guest-initrd,
# and container-initrd for "vrtl run".
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

set -euo pipefail
arch=${3:-i386}
[[ $# -ge 2 && ( $arch == i386 || $arch == x86_64 ) ]] || { echo "usage: $0 LINUX-SOURCE OBJECT-DIR [i386|x86_64]" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$2"
src=$(cd "$1" && pwd) obj=$(cd "$2" && pwd)
nolibc=$src/tools/include/nolibc

target=(-m32 -march=i486)
[[ $arch == i386 ]] || target=(-m64)
compile() {
    "${CC:-gcc}" "${target[@]}" -Os -s -static -nostdlib -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables \
        -include "$nolibc/nolibc.h" -I"$nolibc" -I"$src/usr/include" -o "$2" "$1" -lgcc
}
compile "$here/init.c" "$obj/guest-init"
cat > "$obj/initramfs.list" <<EOF
dir /dev 755 0 0
dir /mnt 755 0 0
nod /dev/console 600 0 0 c 5 1
file /init $obj/guest-init 755 0 0
EOF
if [[ $arch == x86_64 ]]; then
    compile "$here/../../user/vrtl/guest/init.c" "$obj/container-init"
    sed "s|$obj/guest-init |$obj/container-init |" "$obj/initramfs.list" > "$obj/container.list"
    cp "$here/linux-x86_64.config" "$obj/vrtl.config"
else
    cat > "$obj/vrtl.config" <<EOF
CONFIG_M686=y
CONFIG_KERNEL_GZIP=y
CONFIG_PRINTK=y
CONFIG_EARLY_PRINTK=y
CONFIG_TTY=y
CONFIG_SERIAL_8250=y
CONFIG_SERIAL_8250_CONSOLE=y
CONFIG_PCI=y
CONFIG_PCI_GODIRECT=y
CONFIG_VIRTIO_MENU=y
CONFIG_VIRTIO_PCI=y
CONFIG_VIRTIO_PCI_LEGACY=y
CONFIG_BLOCK=y
CONFIG_BLK_DEV=y
CONFIG_VIRTIO_BLK=y
CONFIG_DEVTMPFS=y
CONFIG_EXT2_FS=y
CONFIG_NET=y
CONFIG_PACKET=y
CONFIG_INET=y
CONFIG_IP_PNP=y
CONFIG_IP_PNP_DHCP=y
CONFIG_NETDEVICES=y
CONFIG_VIRTIO_NET=y
CONFIG_BLK_DEV_INITRD=y
CONFIG_INITRAMFS_SOURCE="$obj/initramfs.list"
CONFIG_BINFMT_ELF=y
CONFIG_POSIX_TIMERS=y
CONFIG_HIGH_RES_TIMERS=y
CONFIG_NO_HZ_IDLE=y
EOF
fi
make=(make -s -C "$src" O="$obj" ARCH="$arch")
"${make[@]}" tinyconfig
cat "$obj/vrtl.config" >> "$obj/.config"
"${make[@]}" olddefconfig 2>&1 | { grep -v 'override: reassigning' || true; }
"${make[@]}" -j"$(nproc)" bzImage
if [[ $arch == x86_64 ]]; then
    "$obj/usr/gen_init_cpio" "$obj/initramfs.list" | gzip -9 > "$obj/guest-initrd"
    "$obj/usr/gen_init_cpio" "$obj/container.list" | gzip -9 > "$obj/container-initrd"
fi
ls -l "$obj/arch/x86/boot/bzImage"
