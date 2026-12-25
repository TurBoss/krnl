#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Listings of directories with more names than fit into a page, on ext4, tmpfs, FAT, exFAT, plain ISO 9660 and 9P, and the
reading of directories by libc. test-readonly-links.py does the same for the other file systems.

Needs make INTERACTIVE=1, the ext2_* programs of test-users.py and those in PROGRAMS below, mkfs.fat, mkfs.exfat, btrfs-progs, mtools,
genisoimage and the kernel of the host with its modules.
usage: test-listings.py
"""
import importlib
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

users = importlib.import_module("test-users")
links = importlib.import_module("test-readonly-links")
PROGRAMS = ["find", "test", "wc", "sensors", "sleep", "cmp", "sync", "cp", "rmdir", "dd", "grep", "du", "poweroff", "btrfs"]


# Names beyond ASCII, whose case Linux and the server have to see the same way. The line editor of the shell takes ASCII only.
NAMES = """set -e
cd /exfat
mkdir 'Grüße €'
echo text > 'Grüße €/日本語 😀.txt'
ls 'Grüße €'
cat 'GRÜßE €/日本語 😀.TXT'
mkdir 'grüßE €' 2> /dev/null || echo no second
mv 'grüße €/日本語 😀.txt' ÉTÉ
mv été ñandú
echo Привет > Привет
mv привет ПРИВЕТ
cat Ñandú Привет
ls | cat | while read name; do case $name in ПР*) echo $name;; esac; done
"""


def change_directories(g, at):
    """mkdir, mv and rm on a volume, which fsck checks afterwards"""
    g.check(f"mkdir {at}/one {at}/one/two {at}/one/two/three {at}/other && test -d {at}/one/two/three && echo made", True, "made")
    g.check(f"mkdir {at}/one", False, "File exists")
    g.check(f"mkdir {at}/ONE", False, "File exists")
    g.check(f"mkdir {at}/none/new", False, "No such file")
    # Enough names for several clusters
    g.check(f"cp -r /host/many {at}/one/two/ && mv {at}/one/two {at}/other/moved && ls {at}/one | wc -l", True, "0")
    g.check_many(f"{at}/other/moved/many")
    g.check(f"mv {at}/other {at}/other/moved/below", False, "Invalid argument")
    g.check(f"mv {at}/other/moved/many/*5 {at}/one/ && ls {at}/one | wc -l && ls {at}/other/moved/many | wc -l", True, str(users.MANY + 1 - 70))
    # Over an existing file, and one that is still read
    g.check(f"echo old > {at}/old; echo new > {at}/one/new; mv {at}/one/new {at}/old && cat {at}/old", True, "new")
    g.check(f"echo newer > {at}/newer; (mv {at}/newer {at}/old; cat) < {at}/old && cat {at}/old", True, "new\nnewer")
    g.check(f"(rm {at}/old; cat) < {at}/old && test ! -e {at}/old && echo gone", True, "newer\ngone")
    g.check(f"echo text > {at}/case; mv {at}/case {at}/Case && ls {at} && cat {at}/case", True, "Case")
    g.check(f"mv {at}/Case '{at}/a longer name than before' && cat '{at}/a longer name than before'", True, "text")
    g.check(f"rmdir {at}/other", False, "")
    g.check(f"rmdir {at}/other/moved/three && rm -r {at}/one && ls {at}/one", False, "No such file")


def check_subvolumes(g):
    """Those that Linux made, and new ones"""
    g.check("cat /btrfs/frozen/file /btrfs/copy-of-sub/d/link", True, "of Linux\nof Linux, later")
    g.check("echo no > /btrfs/frozen/file || echo no > /btrfs/frozen/new || rm /btrfs/frozen/file || mkdir /btrfs/frozen/x", False)
    g.check("ls /btrfs/all/sub | wc -l; ls /btrfs/all/clones | wc -l", True, "0\n60")
    g.check("echo x > /btrfs/copy-of-sub/file; cat /btrfs/sub/file", True, "of Linux, later")
    g.check("btrfs subvolume list /btrfs/clones", True, "ro frozen")
    g.check("btrfs subvolume create /btrfs/work && echo one > /btrfs/work/one && echo two > /btrfs/work/two && "
            "btrfs subvolume snapshot -r /btrfs/work /btrfs/kept && rm /btrfs/work/one && echo changed > /btrfs/work/two && cat /btrfs/kept/*", True, "one\ntwo")
    g.check("ls /btrfs/work; cat /btrfs/work/two", True, "two\nchanged")
    g.check("mkdir /btrfs/second && cd /btrfs/second && btrfs subvolume snapshot ../kept . && mv kept work2 && echo more > work2/one; cat ../kept/one work2/one; cd /", True, "one\nmore")
    g.check("test $(stat -c %i /btrfs/kept/one) != $(stat -c %i /btrfs/second/work2/one)", True)
    g.check("btrfs subvolume snapshot /btrfs/clones /btrfs/no", False)
    g.check("btrfs subvolume delete /btrfs/clones", False)
    g.check("mv /btrfs/work/two /btrfs/two && ls /btrfs/work && mv /btrfs/two /btrfs/work/two && cat /btrfs/work/two", True, "changed")  # copies it
    g.check("rmdir /btrfs/work", False)
    g.check("btrfs subvolume snapshot /btrfs /btrfs/whole && ls /btrfs/whole/big | wc -l && ls /btrfs/whole/work | wc -l && cmp /tmp/big /btrfs/whole/big/3", True, "10\n0")
    g.check("exec 3< /btrfs/whole/big/1; btrfs subvolume delete /btrfs/whole; s=$?; exec 3<&-; test $s != 0", True)
    g.check("btrfs subvolume delete /btrfs/whole /btrfs/copy-of-sub && ls /btrfs/whole", False)
    g.check("btrfs subvolume create /btrfs/void && rmdir /btrfs/void && ls /btrfs/void", False)
    g.check("mkdir -m 777 /btrfs/open; cat /btrfs/open/x", False)
    # The space comes back, a little at a time.
    g.check("i=0; while btrfs subvolume list /btrfs | grep -q deleted; do sleep 1; i=$((i + 1)); test $i -lt 15 || break; done; btrfs subvolume list /btrfs | wc -l", True, "6")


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
        btrfs = work / "btrfs.img"
        btrfs.touch()
        os.truncate(btrfs, 20 << 30)  # sparse: as large as for block groups of the usual size
        subprocess.run([users.tool("mkfs.btrfs"), "-q", btrfs], check=True, capture_output=True)
        links.fill_with_linux(work, [("exfat", exfat), ("btrfs", btrfs)])
        (tree / "names.sh").write_text(NAMES)
        g = users.Guest(users.make_disk(work / "users", {"root": "secret-root"}), users.free_port(), [fat, iso, exfat, btrfs],
                        ["-machine", "q35", "-fsdev", f"local,id=fs0,path={tree},security_model=none", "-device", "virtio-9p-pci,fsdev=fs0,mount_tag=host"])
        try:
            g.ready()
            for i, (at, fstype) in enumerate([("/fat rw", "vfat"), ("/iso", "iso9660"), ("/exfat rw", "exfat"), ("/btrfs rw", "btrfs")]):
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
            for at in ("/fat", "/exfat"):
                change_directories(g, at)
            for at in ("/fat", "/exfat", "/btrfs", "/host", "/tmp", "/home"):
                g.check_removal(at)
            g.check("sh /host/names.sh", True, "\n".join(["日本語 😀.txt", "text", "no second", "text", "Привет", "ПРИВЕТ"]))
            # A file without a name while it is open, then extents that are split, trimmed and freed
            g.check("exec 3> /btrfs/gone; echo one >&3; rm /btrfs/gone; echo two >&3; exec 3>&-; ls /btrfs/gone", False)
            # Data that Linux shared between files
            g.check("rm /btrfs/clones/0* /btrfs/clones/5[5-9] && ls /btrfs/clones | wc -l", True, "45")
            g.check("echo changed | dd of=/btrfs/clones/10 bs=4096 seek=5 conv=notrunc 2> /dev/null; cmp /btrfs/clones/10 /btrfs/clones/11", False)
            g.check("cmp /btrfs/clones/11 /btrfs/clones/54 && grep -c 0002559 /btrfs/clones/10 && grep changed /btrfs/clones/10", True, "changed")
            g.check("mkdir /btrfs/many && cp /host/many/*17 /host/many/*27 /btrfs/many/ && ls /btrfs/many | wc -l", True, "14")
            g.check("cp /boot/sh /btrfs/sh && cp /btrfs/sh /btrfs/copy && rm /btrfs/sh && cmp /boot/sh /btrfs/copy", True)
            g.check("echo x | dd of=/btrfs/copy bs=4096 seek=2 conv=notrunc 2> /dev/null; rm /btrfs/many/*17; mv /btrfs/copy /btrfs/many/moved && ls /btrfs/many | wc -l",
                    True, "8")
            # More data than the block group of a new volume has
            g.check("mkdir /btrfs/big && cat /boot/sh /boot/sh /boot/sh /boot/sh > /tmp/four && cat /tmp/four /tmp/four > /tmp/big && "
                    "for i in 0 1 2 3 4 5 6 7 8 9; do cp /tmp/big /btrfs/big/$i || exit 1; done; cmp /tmp/big /btrfs/big/9 && du -s /btrfs/big", True)
            g.check("cat /btrfs/.ctl", True, "chunks=")
            # Small files share a transaction, "sync" ends it, and so does "poweroff" below
            g.check("date=$(stat /btrfs/big/9); echo \"$date\"", True, time.strftime("%Y-"))
            out = g.check("sync; cat /btrfs/.ctl > /tmp/before; mkdir /btrfs/small && for i in 0 1 2 3 4 5 6 7 8 9; do for j in 0 1 2 3 4 5 6 7 8 9; do "
                    "echo $i$j > /btrfs/small/$i$j || exit 1; done; done; cat /tmp/before /btrfs/.ctl", True, "gen=")
            first, last = map(int, re.findall(r" rw=1 gen=(\d+)", out)[-2:])
            ok = last - first <= 5
            g.passed, g.failed = g.passed + ok, g.failed + (not ok)
            if not ok:
                print(f"FAIL: {last - first} transactions for 100 small files")
            check_subvolumes(g)
            g.check("sync; for i in fat exfat btrfs; do echo umount /$i > /proc/svc; done", True)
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
            g.check("usertest write /dev/i2c/ctl scan", True, "write: 4")  # kCapHwCtl of the root session
            g.check("usertest mask 0x90 write /dev/i2c/ctl scan", False, f"write: {-4}")
            g.check("ls /dev/hwmon", True, "i2c")
            g.check("sensors -u", True)
            g.check("echo start gpu-srv > /proc/svc; sleep 1; echo start wm-srv > /proc/svc; sleep 1; ls /wm | wc -l", True, "2")
            out = g.check("echo mount /dev/blk4 /btrfs rw > /proc/svc; cat /btrfs/.ctl; echo x > /btrfs/by-timer; sleep 6; cat /btrfs/.ctl", True, "gen=")
            first, last = map(int, re.findall(r" rw=1 gen=(\d+)", out)[-2:])
            ok = last == first + 1
            g.passed, g.failed = g.passed + ok, g.failed + (not ok)
            if not ok:
                print(f"FAIL: {last - first} transactions in 6 s")
            g.vm.stdin.write(b"echo last > /btrfs/by-poweroff; poweroff\n")
            g.vm.stdin.flush()
            try:
                g.vm.communicate(timeout=20)
                g.passed += 1
            except subprocess.TimeoutExpired:
                g.failed += 1
                print("FAIL: poweroff")
        finally:
            g.vm.kill()
            g.vm.wait()
        for image, program, *how in ((fat, "fsck.fat", "-n"), (exfat, "fsck.exfat", "-n"), (btrfs, "btrfs", "check", "--readonly", "--check-data-csum")):
            r = subprocess.run([users.tool(program), *how, image], capture_output=True, text=True)
            g.passed, g.failed = g.passed + (r.returncode == 0), g.failed + (r.returncode != 0)
            if r.returncode:
                print(f"FAIL: {program}:\n{r.stdout[-1500:]}{r.stderr[-500:]}")
        found = set(re.findall(r"^look: (.+)$", links.fill_with_linux(work, [("exfat", exfat), ("btrfs", btrfs)], "look"), re.M))
        missing = {"Grüße €/", "ñandú", "ПРИВЕТ", "d/grün €", "a longer name than before", "other/moved/", "many/zz-directory/", "many/moved", "clones/10", "big/9", "small/99", "by-timer", "by-poweroff", "by-linux", "frozen/file", "all/clones/11", "work/two", "kept/one", "second/work2/two"} - found
        ok = not missing and "ÉTÉ" not in found and len(found) > users.MANY
        g.passed, g.failed = g.passed + ok, g.failed + (not ok)
        if not ok:
            print(f"FAIL: Linux finds {len(found)} files, but not {missing}")
    print(f"test-listings: {g.passed} passed, {g.failed} failed")
    return g.failed != 0


if __name__ == "__main__":
    sys.exit(main())
