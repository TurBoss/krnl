#!/bin/bash
# Kills blk-srv in an x86_64 guest under write and read load, checks the files after a reboot and e2fsck of the root partition
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# Needs the test image with the POSIX shell: make ARCH=x86_64 INTERACTIVE=1 DISK_IMG=build/test-disk.img all build/test-disk.img
# The root grows to 80 MiB and the guest has 128 MiB, so that files outrun the caches of ext2-srv and blk-srv.
# STOP=restart ends blk-srv in order (it syncs first), PORT the rshd forward. The guest prints "[blk] ...: new server".
set -u
cd "$(dirname "$0")/.."
PORT=${PORT:-25234} WAIT=${WAIT:-65} # 60 s of a stable blk-srv start the crash count of init anew
dir=tmp/blk-restart
mkdir -p $dir
qpid=
boot() {
  rm -f $dir/serial$1.log
  nice -n 10 qemu-system-x86_64 -machine pc -smp 2 -display none -no-reboot -m 128M -serial file:$dir/serial$1.log -monitor none \
    -drive if=pflash,format=raw,readonly=on,file=/usr/share/qemu/edk2-x86_64-code.fd \
    -drive file=$dir/disk.img,format=raw,if=none,id=hd0 -device virtio-blk-pci,drive=hd0,disable-modern=on \
    -drive file=$dir/raw.img,format=raw,if=none,id=hd1 -device virtio-blk-pci,drive=hd1,disable-modern=on \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:$PORT-:2323 -device virtio-net-pci,netdev=net0,disable-modern=on \
    -kernel build/x86_64-efi/esp/EFI/BOOT/BOOTX64.EFI -append 'root=/dev/blk0p2 rshd.password=dbg' &
  qpid=$!
  for _ in $(seq 1 120); do grep -aq "remote login on tcp" $dir/serial$1.log 2>/dev/null && return 0; sleep 1; done
  echo "boot $1: no rshd"; kill $qpid; exit 1
}
session() { # lines for the shell, WAIT seconds apart
  local out=$1; shift
  sleep 3
  { sleep 2; printf 'dbg\r\n'; sleep 2; for l in "$@"; do printf '%s\r\n' "$l"; sleep $WAIT; done; printf 'poweroff\r\n'; sleep 5; } \
    | timeout 900 socat - TCP:127.0.0.1:$PORT | tr -d '\r' > $out
  sleep 5; kill $qpid 2>/dev/null; wait $qpid 2>/dev/null
}

dd if=build/test-disk.img of=$dir/root.img bs=512 skip=2048 status=none
truncate -s 80M $dir/root.img && /sbin/resize2fs -f $dir/root.img >/dev/null 2>&1 || { echo "resize2fs failed"; exit 1; }
cp build/test-disk.img $dir/disk.img && truncate -s 81M $dir/disk.img
dd if=$dir/root.img of=$dir/disk.img bs=512 seek=2048 conv=notrunc status=none
echo 'start=2048, size=+, type=83' | /sbin/sfdisk -q -N 2 $dir/disk.img >/dev/null 2>&1 || { echo "sfdisk failed"; exit 1; }
rm -f $dir/raw.img && truncate -s 48M $dir/raw.img

K="echo ${STOP:-kill} blk-srv > /proc/svc"
boot 1
session $dir/session1.txt \
  "blkload write /b0 16384 9 & sleep 2; $K; sleep 2; $K; wait; echo w0=\$?; blkload check /b0 16384 9; echo c0=\$?" \
  "blkload write /b1 16384 8 & sleep 1; $K; $K; sleep 1; $K; wait; echo w1=\$?; blkload check /b1 16384 8; echo c1=\$?" \
  "blkload write /b2 4096 7 sync & sleep 2; $K; sleep 2; $K; wait; echo w2=\$?; blkload check /b2 4096 7; echo c2=\$?" \
  "blkload check /b0 16384 9 & sleep 1; $K; wait; echo r0=\$?" \
  "for s in 1 2 3 4 5 6 7 8; do blkload devwrite /dev/blk1 40960 \$s && blkload devcheck /dev/blk1 40960 \$s || echo d\$s=1; done & sleep 1; $K; sleep 1; $K; sleep 1; $K; wait"
boot 2
session $dir/session2.txt \
  'blkload check /b0 16384 9; echo c0=$?; blkload check /b1 16384 8; echo c1=$?; blkload check /b2 4096 7; echo c2=$?; blkload devcheck /dev/blk1 40960 8; echo d=$?'

dd if=$dir/disk.img of=$dir/root.img bs=512 skip=2048 status=none
/sbin/e2fsck -fn $dir/root.img > $dir/fsck.txt 2>&1
fsck=$?
grep -a "\[blk\]\|\[init\] blk-srv" $dir/serial1.log
grep -q "krnl sh (type" $dir/session1.txt && echo "blk-restart: the image has the krnl sh, build it with INTERACTIVE=1"
results=$(cat $dir/session1.txt $dir/session2.txt | grep -o '^[wcrd][0-9]*=[0-9]*')
echo $results
want='w0=0 c0=0 w1=0 c1=0 w2=0 c2=0 r0=0 c0=0 c1=0 c2=0 d=0'
if [ "$fsck" = 0 ] && [ "$(echo $results)" = "$want" ]; then echo "blk-restart: PASS"; rm -rf $dir; exit 0; fi
echo "blk-restart: FAIL (e2fsck $fsck, logs in $dir)"
exit 1
