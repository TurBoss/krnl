#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""mkfs.fat, mkfs.exfat, mkfs.btrfs, mkfs.ext2, fsck.fat, fsck.exfat and fsck.btrfs in an x86_64 guest: make volumes, use them, check them, and repair damaged ones.
fsck.fat, fsck.exfat, btrfs check, e2fsck and Linux judge on the host.

Needs make ARCH=x86_64 INTERACTIVE=1 with the programs in TOOLS and those named below, dosfstools, exfat-utils or exfatprogs, btrfs-progs, mtools, e2fsprogs, a C++ compiler with
ASan, a static C library and the kernel of the host with its modules. The damage is that of test-fat-tools.sh, test-exfat-tools.sh and test-btrfs-tools.sh."""

import importlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import time

import sys
sys.path.insert(0, "scripts")
fat = importlib.import_module("test-fat")
links = importlib.import_module("test-readonly-links")

TOOLS = ("cat", "cp", "sync", "cmp", "ls", "mkdir", "rm", "ln", "mv", "stat", "seq", "mkfs.ext2", "mkfs.fat", "mkfs.exfat", "mkfs.btrfs", "fsck.fat", "fsck.exfat", "fsck.btrfs", "btrfs")
FLAGS = "-std=c++20 -O1 -fsanitize=address,undefined -I. -Ifs/btrfs-srv -Iinclude -Iuser".split()
MIB = 1 << 20


class Disk:
    floppy = False

    def __init__(self, directory, name, size, parted=False):
        self.name, self.image, self.start = name, directory / f"{name}.img", 0
        with open(self.image, "wb") as f:
            f.truncate(size * MIB)
            if parted:
                self.start = 2048
                f.seek(446)
                f.write(struct.pack("<8B2I", 0, 0, 0, 0, 0x0C, 0, 0, 0, 2048, size * MIB // 512 - 2048) + bytes(48) + b"\x55\xaa")

    def plain(self):
        """The file system without the partition table"""
        if not self.start:
            return self.image
        out = self.image.with_suffix(".part")
        fat.host("dd", f"if={self.image}", f"of={out}", "bs=1M", "skip=1", "conv=sparse", "status=none")
        return out


def judge(*args):
    r = subprocess.run([str(a) for a in args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        raise RuntimeError(f"{' '.join(map(str, args))}: {r.stdout.decode(errors='replace')}")
    return r.stdout.decode(errors="replace")


def damaged(directory, tools):
    """Volumes with files, damaged in ways that a repair can solve"""
    files = directory / "files"
    (files / "below").mkdir(parents=True)
    for i in range(30):
        (files / f"f{i}").write_text("x" * i * 997)
        (files / "below" / f"a longer name {i}").write_text("y" * i * 499)
    disks = []
    for name, seed in ("fat-a", 3), ("fat-b", 8):
        d = Disk(directory, name, 40)
        fat.host("mkfs.fat", "-F", 32, "-s", 1, d.image)
        fat.host("mcopy", "-s", "-i", d.image, *files.iterdir(), "::/")
        fat.host(tools["fat"], "damage", d.image, seed)
        d.check = "fsck.fat"
        disks.append(d)
    for name, seed in ("exfat-a", 6), ("exfat-b", 11):
        d = Disk(directory, name, 40)
        fat.host(tools["exfat"], "make", d.image)
        fat.host(tools["exfat"], "fill", d.image, seed)
        fat.host(tools["exfat"], "damage", d.image, seed)
        d.check = "fsck.exfat"
        disks.append(d)
    for name, kind, seed in ("btrfs-space", "space", 5), ("btrfs-files", "files", 6):
        d = Disk(directory, name, 160)
        fat.host("mkfs.btrfs", "-q", "-r", files, d.image)
        fat.host(tools["btrfs"], "damage", d.image, seed, kind)
        d.check = "fsck.btrfs"
        disks.append(d)
    for d in disks:
        if subprocess.run([tools[d.check[5:]], "check", d.image], stdout=subprocess.DEVNULL).returncode != 4:
            raise RuntimeError(f"{d.name}: not damaged")
    d = Disk(directory, "btrfs-copies", 1500)
    (files / "large").write_bytes(os.urandom(200 * MIB))
    fat.host("mkfs.btrfs", "-q", "-m", "dup", "-d", "dup", "--rootdir", files, d.image)
    d.bad = int(fat.host(tools["btrfs"], "damage", d.image, 5, "one-copy"))
    d.check = "scrub"
    return disks + [d]


def hard_links(guest, at):
    """Names of one file, also so many that Linux and krnl need a second kind of item for them"""
    guest.run(f"mkdir {at}/links && echo one > {at}/links/a && ln {at}/links/a {at}/links/b && echo two > {at}/links/b && cat {at}/links/a", "two")
    guest.run(f"ln {at}/links/a {at}/links/b", "File exists", status=1)
    guest.run(f"ln {at}/links {at}/made/dir", status=1)
    guest.run(f"for i in $(seq 1 90); do ln {at}/links/a {at}/links/{'n' * 150}$i || break; done; stat -c %h {at}/links/a", "92")
    guest.run(f"for i in $(seq 1 2 90); do rm {at}/links/{'n' * 150}$i || break; done; mv {at}/links/{'n' * 150}90 {at}/made/moved && stat -c %h {at}/made/moved", "47")
    guest.run(f"btrfs subvolume create {at}/work && ln {at}/links/a {at}/work/a", "ross-device", status=1)
    guest.run(f"ln {at}/links/a /ext2/a", "ross-device", status=1)


def compression(guest, at):
    """New files in a directory with the property are compressed, if that makes them smaller"""
    guest.run(f"btrfs property set {at}/made compression lzo", "only zstd and none", status=1)
    guest.run(f"btrfs property get {at}/none", "No such file", status=1)
    guest.run(f"mkdir {at}/packed && btrfs property set {at}/packed compression zstd && mkdir {at}/packed/sub && cp /ext2/text /ext2/new {at}/packed/sub")
    guest.run(f"btrfs property get {at}/packed/sub/text compression", "compression=zstd")
    guest.run(f"cmp /ext2/text {at}/packed/sub/text && cmp /ext2/new {at}/packed/sub/new")
    guest.run(f"cp /ext2/text {at}/packed/plain && btrfs property set {at}/packed/plain compression none && cp /ext2/text {at}/packed/plain")
    guest.run(f"btrfs property set {at}/packed compression '' && cp /ext2/text {at}/packed/later")
    if "compression" in guest.run(f"btrfs property get {at}/packed/later"):
        raise RuntimeError("a file has a property that its directory had before")


def scrub(guest, at):
    """In the background, while files change"""
    guest.run(f"btrfs scrub status {at}", "no scrub since")
    guest.run(f"btrfs scrub cancel {at}", "no scrub is running", status=1)
    guest.run(f"btrfs scrub start {at} && for i in 0 1 2 3 4 5 6 7 8 9; do cp /ext2/text {at}/scrubbed$i && rm {at}/scrubbed$i || break; done")
    for _ in range(60):
        out = guest.run(f"btrfs scrub status {at}")
        if "running" not in out:
            break
        time.sleep(0.5)
    if not re.search(r"Status: +finished", out) or "no errors found" not in out:
        raise RuntimeError(f"scrub: {out}")
    guest.run(f"btrfs scrub start -B -r {at}", "finished")
    if "scrub" in guest.run(f"btrfs subvolume list {at}"):
        raise RuntimeError("the list of subvolumes has more than these")


def scrub_damaged(guest, disk):
    """Repairs copies while the volume is in use"""
    at = f"/{disk.name}"
    guest.run(f"(echo mount {disk.device} {at} rw > /proc/svc)")
    guest.run(f"cp /ext2/new {at}/before")
    work = f"for i in {' '.join(map(str, range(20)))}; do cp /ext2/new {at}/new && cmp /ext2/new {at}/new || break; done; cmp /ext2/new {at}/new"
    times = []
    for start in f"btrfs scrub start {at} && ", "": # in one line with the work, as the kernel log goes to this console, too
        began = time.monotonic()
        guest.run(start + work, timeout=120)
        times.append(time.monotonic() - began)
        time.sleep(3)
    for _ in range(60):
        out = guest.run(f"btrfs scrub status {at}")
        if not re.search(r"Status: +running", out):
            break
        time.sleep(1)
    if not re.search(rf"Status: +finished.*Corrected: +{disk.bad}\s+Correctable: +0\s+Uncorrectable: +0", out, re.S):
        raise RuntimeError(f"scrub of {disk.bad} damaged copies: {out}")
    guest.run(f"btrfs scrub start -B {at}", "no errors found")
    guest.run(f"(echo umount {at} > /proc/svc)")
    fat.passed(f"{disk.name}: {disk.bad} copies repaired by scrub, 20 files copied in {times[0]:.1f} s meanwhile, {times[1]:.1f} s later")


def make_and_use(guest, disk, device, mkfs, force, fsck):
    at = f"/{disk.name}"
    guest.run(f"{mkfs} {device}", timeout=60)
    guest.run(f"{mkfs} {device}", f"use {force} to overwrite", status=1)
    guest.run(f"{mkfs} {force} {device}", timeout=60)
    guest.run(f"(echo mount {device} {at} rw > /proc/svc)")
    guest.run(f"cp /ext2/new {at}/new.bin") # waits for the server to have the device
    guest.run(f"{mkfs} {force} {device}", "in use", status=1)
    guest.run(f"mkdir {at}/made")
    guest.run(f"for i in {' '.join(map(str, range(30)))}; do echo $i > '{at}/made/Entry number '$i || break; done")
    if fsck == "fsck.btrfs":
        hard_links(guest, at)
        compression(guest, at)
        scrub(guest, at)
        guest.run(f"btrfs subvolume snapshot {at} {at}/snap")
        guest.run(f"rm {at}/new.bin")
        guest.run(f"cp /ext2/new {at}/new.bin")
    if fsck:
        guest.run(f"{fsck} {device}", "in use", status=1)
    guest.run(f"(echo umount {at} > /proc/svc)")
    if fsck:
        guest.run(f"{fsck} {device}")
    if fsck == "fsck.btrfs":
        guest.run(f"{fsck} -d {device}", "3 subvolumes")
    guest.run(f"(echo mount {device} {at} > /proc/svc)")
    guest.run(f"cmp /ext2/new {at}/new.bin")
    guest.run(f"cat '{at}/made/Entry number 29'", "29")
    if fsck == "fsck.btrfs":
        guest.run(f"cat {at}/snap/made/moved && stat -c %h {at}/links/b", "47")
        guest.run(f"for i in sub/text plain later; do cmp /ext2/text {at}/packed/$i || break; done && cmp /ext2/new {at}/packed/sub/new")
        guest.run(f"btrfs property get {at}/packed/plain", "compression=none")
    guest.run(f"(echo umount {at} > /proc/svc)")
    fat.passed(f"{disk.name}: {mkfs}, used{', ' + fsck if fsck else ''}")


def linux_reads(directory, image, text):
    """Linux has the same data in the compressed files, in less space"""
    tree = judge("btrfs", "inspect-internal", "dump-tree", "-t", "fs", image)
    sizes = [tuple(map(int, m)) for m in re.findall(r"extent data disk byte \d+ nr (\d+)\n.*? nr (\d+) ram \d+\n\s*extent compression 3 ", tree)]
    disk, data = map(sum, zip(*sizes))
    if data < len(text) or disk * 2 > data:
        raise RuntimeError(f"{data} bytes are compressed to {disk}")
    want = 14695981039346656037
    for b in text:
        want = (want ^ b) * 1099511628211 % 2**64
    out = links.fill_with_linux(directory, [("btrfs", image)], "dump")
    for name in "packed/sub/text", "packed/plain", "packed/later":
        if not re.search(rf"\./{name} .* data {want:x} ", out):
            raise RuntimeError(f"Linux reads something else from {name}")
    fat.passed(f"Linux reads the compressed files, {disk} bytes for {data}")


def main(directory):
    tools = {kind: directory / f"{kind}-tools" for kind in ("fat", "exfat", "btrfs")}
    builds = [subprocess.Popen(["c++", *FLAGS, f"tests/{kind}_tools.cc", "-o", tool]) for kind, tool in tools.items()]
    if any([b.wait() for b in builds]):
        raise RuntimeError("cannot build the tools for the host")
    root, system = directory / "root", directory / "system.img"
    (root / "bin").mkdir(parents=True)
    for tool in TOOLS:
        shutil.copy(f"build/x86_64/user/ext2_{tool}.elf", root / "bin" / tool)
    (root / "new").write_bytes(os.urandom(700077))
    text = "".join(f"line {i} of a text, {i * i % 9973}\n" for i in range(50000)).encode()
    (root / "text").write_bytes(text)
    fat.host("mke2fs", "-q", "-t", "ext2", "-F", "-d", root, system, "64M")
    new = [Disk(directory, "part", 100, parted=True), Disk(directory, "small", 8), Disk(directory, "btrfs", 300), Disk(directory, "second", 40), Disk(directory, "exfat", 100, parted=True)]
    broken = damaged(directory, tools)

    for disks in new, broken[:3], broken[3:]: # a controller has six ports
        guest = fat.Guest(system, disks)
        try:
            if disks is new:
                make_and_use(guest, new[0], new[0].device + "p1", "mkfs.fat -F 32 -n KRNL", "-I", "fsck.fat")
                make_and_use(guest, new[1], new[1].device, "mkfs.fat", "-I", "fsck.fat")
                make_and_use(guest, new[2], new[2].device, "mkfs.btrfs -L krnl", "-f", "fsck.btrfs")
                make_and_use(guest, new[3], new[3].device, "mkfs.ext2 -L krnl", "-F", None)
                make_and_use(guest, new[4], new[4].device + "p1", "mkfs.exfat -L Größe", "-I", "fsck.exfat")
                guest.run(f"fsck.exfat {new[1].device}", "no exFAT", status=1)
                guest.run(f"mkfs.fat -F 12 {new[2].device}", "a btrfs file system", status=1)
                guest.run(f"fsck.fat {new[2].device}", "no FAT", status=1)
                guest.run(f"fsck.btrfs {new[1].device}", "no btrfs", status=1)
                continue
            for d in disks:
                if d.check == "scrub":
                    scrub_damaged(guest, d)
                    continue
                guest.run(f"{d.check} {d.device}", status=1)
                guest.run(f"{d.check} -y {d.device}; test $? -eq 1")
                guest.run(f"{d.check} {d.device}")
                fat.passed(f"{d.name}: damage found and repaired")
        finally:
            guest.run("sync")
            guest.stop()

    part = new[0].plain()
    if struct.unpack_from("<I", part.read_bytes(), 28)[0] != new[0].start:
        raise RuntimeError("the FAT volume does not know where its partition starts")
    exfat = new[4].plain()
    if struct.unpack_from("<Q", exfat.read_bytes(), 64)[0] != new[4].start:
        raise RuntimeError("the exFAT volume does not know where its partition starts")
    for image in exfat, broken[2].image, broken[3].image:
        judge("fsck.exfat", "-n", image)
    for image in part, new[1].image, broken[0].image, broken[1].image:
        judge("fsck.fat", "-n", image)
    if "KRNL" not in fat.host("mlabel", "-s", "-i", part, "::"):
        raise RuntimeError("no label")
    judge("e2fsck", "-fn", new[3].image)
    btrfs = [new[2], *broken[4:]]
    for d in btrfs:
        judge("btrfs", "check", "--check-data-csum", d.image)
    fat.passed("fsck.fat, fsck.exfat, btrfs check and e2fsck find no damage")
    linux_reads(directory, new[2].image, text)
    exfats = [exfat, broken[2].image, broken[3].image]
    links.fill_with_linux(directory, [("btrfs", d.image) for d in btrfs] + [("exfat", i) for i in exfats])
    for image in exfats:
        judge("fsck.exfat", "-n", image)
        judge(tools["exfat"], "check", image)
    for d in btrfs:
        judge("btrfs", "check", d.image)
        judge(tools["btrfs"], "data", d.image)
    fat.passed("Linux writes on the btrfs and exFAT volumes, and our fsck agrees with what it wrote")


if __name__ == "__main__":
    os.makedirs("build", exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="volumes-", dir="build", delete=not os.environ.get("KEEP")) as work:
        main(Path(work).resolve())
