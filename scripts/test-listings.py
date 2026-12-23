#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Listings of directories with more names than fit into a page, on ext4, tmpfs, FAT, exFAT, plain ISO 9660 and 9P, and the
reading of directories by libc. test-readonly-links.py does the same for the other file systems.

Needs make INTERACTIVE=1, the ext2_* programs of test-users.py and those in PROGRAMS below, mkfs.fat, mkfs.exfat, mtools,
genisoimage and the kernel of the host with its modules.
usage: test-listings.py
"""
import importlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

users = importlib.import_module("test-users")
links = importlib.import_module("test-readonly-links")
PROGRAMS = ["find", "test", "wc", "sensors", "sleep", "cmp", "sync", "cp"]


def main():
    users.TOOLS += PROGRAMS
    with tempfile.TemporaryDirectory(dir="build") as work:
        work = Path(work)
        tree = work / "tree"
        tree.mkdir()
        users.make_many(tree / "many")
        (tree / "file").write_text("text\n")
        fat, iso = work / "fat.img", work / "plain.iso"
        fat.touch()
        os.truncate(fat, 64 << 20)
        subprocess.run([users.tool("mkfs.fat"), "-F", "32", "-s", "1", fat], check=True, capture_output=True)
        subprocess.run([users.tool("mcopy"), "-s", "-i", fat, tree / "many", tree / "file", "::"], check=True)
        subprocess.run([users.tool("genisoimage"), "-quiet", "-o", iso, tree], check=True, capture_output=True)
        exfat = work / "exfat.img"
        exfat.touch()
        os.truncate(exfat, 64 << 20)
        subprocess.run([users.tool("mkfs.exfat"), exfat], check=True, capture_output=True)
        links.fill_with_linux(work, [("exfat", exfat)])
        g = users.Guest(users.make_disk(work / "users", {"root": "secret-root"}), users.free_port(), [fat, iso, exfat],
                        ["-machine", "q35", "-fsdev", f"local,id=fs0,path={tree},security_model=none,readonly=on", "-device", "virtio-9p-pci,fsdev=fs0,mount_tag=host"])
        try:
            g.ready()
            for i, (at, fstype) in enumerate([("/fat rw", "vfat"), ("/iso", "iso9660"), ("/exfat rw", "exfat")]):
                g.check(f"echo 'mount /dev/blk{i + 1} {at}' > /proc/svc; cat /proc/mounts", True, f" {at.split()[0]} {fstype}")
            g.check("cat /fat/file /iso/file", True, "text")
            g.check_many("/fat/many")
            # Names of 8.3 characters without Rock Ridge
            g.check_many_count("/iso/MANY")
            g.check("ls /iso", True, "FILE")
            g.check("echo start p9-srv > /proc/svc; sleep 1", True)
            g.check("cat /host/file", True, "text")
            g.check_many("/host/many")
            g.check_many("/exfat/many")
            # New files in directories of many sectors, then removed again in part
            g.check("cp -r /host/many /fat/new && cp /boot/sh /fat/new/a-program && sync && cmp /boot/sh /fat/new/a-program", True)
            g.check("rm /fat/new/*1 && ls /fat/new | wc -l", True, str(users.MANY - 70 + 2))
            g.check("cp /host/many/*7 /exfat/ && cp /boot/sh /exfat/a-program && cmp /boot/sh /exfat/a-program && ls /exfat/*7 | wc -l", True, "70")
            g.check("sync; echo umount /fat > /proc/svc; echo umount /exfat > /proc/svc", True)
            # 255 bytes: the longest name
            g.check(f"mkdir /tmp/{'d' * 255} && ls -l /tmp | wc -l && test -d /tmp/{'d' * 255} && find /tmp -type d | wc -l", True, "2")
            for at in ("/many", "/tmp/many"):
                g.check(f"cp -r /host/many {at}", True)
                g.check_many(at)
                # chown reads directories by libc
                g.check(f"chown -R 1000 {at} && ls -ln {at} | wc -l", True)
                g.check(f"stat {at}/{users.MANY_NAME % (users.MANY - 1)}", True, "1000")
                g.check(f"rm -r {at} && ls {at}", False)
            # Directories of device servers
            g.check("ls /dev/pts", True, "ptmx")
            g.check('test "$(ls /dev/pts/0 | wc -l)" -eq 3 && echo three', True, "three")
            g.check("test -d /dev/pts/0 && test -e /dev/pts/0/ctl && echo there", True, "there")
            g.check("ls /dev/pts/99", False)
            g.check("ls /dev/i2c", True, "spd")
            g.check("ls /dev/hwmon", True, "i2c")
            g.check("sensors -u", True)
            g.check("echo start gpu-srv > /proc/svc; sleep 1; echo start wm-srv > /proc/svc; sleep 1; ls /wm | wc -l", True, "2")
        finally:
            g.vm.kill()
            g.vm.wait()
        for image, program in ((fat, "fsck.fat"), (exfat, "fsck.exfat")):
            r = subprocess.run([users.tool(program), "-n", image], capture_output=True, text=True)
            g.passed, g.failed = g.passed + (r.returncode == 0), g.failed + (r.returncode != 0)
            if r.returncode:
                print(f"FAIL: {program}:\n{r.stdout[-1500:]}{r.stderr[-500:]}")
    print(f"test-listings: {g.passed} passed, {g.failed} failed")
    return g.failed != 0


if __name__ == "__main__":
    sys.exit(main())
