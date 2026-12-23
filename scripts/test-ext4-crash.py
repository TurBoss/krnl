#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Kill an interactive x86_64 guest while it writes to an ext4 volume, then boot it again and check the volume."""

import argparse
from pathlib import Path
import random
import re
import shutil
import subprocess
import tempfile
import time

from rivr_console import RivrConsole

TOOLS = ("cat", "cmp", "ls", "mkdir", "mv", "rm", "umount", "wc")
WRITER = r"""i=0
mkdir -p /data/w
while true; do
  i=$((i+1))
  cat /ext2/seed /ext2/seed > /data/w/a$i
  echo "file $i" > /data/w/b$i
  mv /data/w/b$i /data/w/c$i
  [ $i -gt 20 ] && rm /data/w/a$((i-20))
  if [ $((i%7)) = 0 ]; then echo sync > /data/.ctl && echo "synced=$i"; fi
done
"""


def boot(tools, disk, kernel):
    vm = subprocess.Popen(
        ["qemu-system-x86_64", "-machine", "pc", "-accel", "kvm", "-accel", "tcg", "-cpu", "max", "-smp", "2", "-m", "256M",
         "-display", "none", "-serial", "stdio", "-monitor", "none", "-no-reboot", "-nic", "none",
         "-drive", f"file={tools},format=raw,if=none,id=hd0", "-device", "virtio-blk-pci,drive=hd0,disable-modern=on",
         "-drive", f"file={disk},format=raw,if=none,id=hd1", "-device", "virtio-blk-pci,drive=hd1,disable-modern=on",
         "-kernel", kernel, "-append", ""],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        console = RivrConsole(vm)
        console.mount_disk("/dev/blk0")
        run(console, "echo mount /dev/blk1 /data rw > /proc/svc")
        return vm, console
    except BaseException:
        vm.kill()
        raise


def run(console, line, timeout=30):
    output, body = console.command(line, timeout)
    if console.status() != 0:
        raise RuntimeError(f"{line}: {body.decode(errors='replace')}")
    return output.decode(errors="replace")


def fsck(disk, *flags):
    result = subprocess.run(["/sbin/e2fsck", "-f", *flags, disk], capture_output=True, text=True)
    return result.returncode, result.stdout + result.stderr


def test(directory, rounds, options, kernel):
    root, tools, disk, copy = (directory / name for name in ("root", "tools.img", "disk.img", "copy.img"))
    (root / "bin").mkdir(parents=True)
    for tool in TOOLS:
        shutil.copy(f"build/x86_64/user/ext2_{tool}.elf", root / "bin" / tool)
    (root / "seed").write_bytes(random.Random(1).randbytes(150000))
    (root / "writer.sh").write_text(WRITER)
    subprocess.run(["/sbin/mke2fs", "-q", "-F", "-t", "ext2", "-d", root, tools, "32M"], check=True)
    subprocess.run(["/sbin/mke2fs", "-q", "-F", *options.split(), disk, "128M"], check=True)
    for number in range(rounds):
        vm, console = boot(tools, disk, kernel)
        try:
            if number:
                names = run(console, "ls /data/w | wc -l")
                print(f"  {names.strip()} names after the replay")
                for i in (synced - 1, synced):
                    if f"file {i}" not in run(console, f"cat /data/w/c{i}"):
                        raise RuntimeError(f"c{i} was lost")
                    run(console, f"cat /ext2/seed /ext2/seed | cmp - /data/w/a{i}")
                run(console, "rm -r /data/w", 60)
            console.send(b"sh /ext2/writer.sh\r")
            time.sleep(random.uniform(2, 9))
        finally:
            vm.kill()  # SIGKILL: requests that have not reached the image are lost
            rest = vm.stdout.read()
            vm.wait()
        done = re.findall(rb"synced=(\d+)", bytes(console.pending) + rest)
        if not done:
            raise RuntimeError(f"the guest wrote nothing: {(bytes(console.pending) + rest)[-800:]!r}")
        synced = int(done[-1])
        shutil.copy(disk, copy)
        code, text = fsck(copy, "-y")  # replays by itself
        if code > 1 or "? yes" in text.replace("Optimize? yes", ""):
            raise RuntimeError(f"e2fsck after the kill: {text}")
        print(f"round {number + 1}: killed after sync {synced}, journal {'replayed' if 'recovering journal' in text else 'empty'} by e2fsck")
    vm, console = boot(tools, disk, kernel)
    try:
        run(console, "rm -r /data/w", 60)
        run(console, "umount /data")
    finally:
        vm.kill()
        vm.wait()
    code, text = fsck(disk, "-n")
    if code:
        raise RuntimeError(f"e2fsck after umount: {text}")
    print("clean after umount")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--options", default="-t ext4", help="of mke2fs")
    parser.add_argument("--kernel", default="build/x86_64-efi/krnl.bzImage")
    parser.add_argument("--dir", help="for the images, default: a temporary directory")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=args.dir) as tmp:
        test(Path(tmp), args.rounds, args.options, args.kernel)
