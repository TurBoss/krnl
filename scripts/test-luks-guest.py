#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Open LUKS volumes of cryptsetup in an x86_64 guest, write to them there, and check with OpenSSL and e2fsck on the host."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import tempfile
import time

from rivr_console import RivrConsole

TOOLS = ("luks", "cat", "dd", "cp", "sync", "cmp", "ls", "mkdir", "rm", "mkfs.ext2", "shasum")
MIB = 1 << 20
os.environ["PATH"] += ":/sbin:/usr/sbin"


def host(*args, **options):
    return subprocess.run([str(a) for a in args], check=True, stdout=subprocess.PIPE, **options).stdout


def passed(text):
    print(f"ok: {text}", flush=True)


class Volume:
    """An image that cryptsetup made, with a file system encrypted by OpenSSL, in a partition if `parted`."""

    def __init__(self, directory, name, size, sector, fs, *options, parted=False):
        self.name, self.sector, self.image, self.key = name, sector, directory / f"{name}.img", directory / f"{name}.key"
        self.directory = directory
        self.key.write_bytes(os.urandom(64))
        with open(self.image, "wb") as f:
            f.truncate(size * MIB)
        host("cryptsetup", "luksFormat", "--batch-mode", "--disable-locks", "--key-size", 512, "--volume-key-file", self.key, "--key-file",
             directory / "pass", *options, self.image)
        dump = host("cryptsetup", "luksDump", "--disable-locks", self.image).decode()
        old = re.search(r"Payload offset:\s*(\d+)", dump)
        self.offset = int(old[1]) * 512 if old else int(re.search(r"offset: (\d+) \[bytes\]", dump)[1])
        root = directory / f"{name}.root"
        root.mkdir()
        self.data = os.urandom(3 * MIB + 123)
        (root / "random").write_bytes(self.data)
        self.plain = directory / f"{name}.plain"
        host("mke2fs", "-q", "-t", fs, "-b", 4096, "-F", "-d", root, self.plain, f"{size - self.offset // MIB}M")
        if parted:
            table = directory / "table"
            with open(table, "wb") as f:
                f.truncate(MIB)
                f.seek(446)
                f.write(struct.pack("<8B2I", 0, 0, 0, 0, 0x83, 0, 0, 0, 2048, self.plain.stat().st_size // 512 - 2048) + bytes(48) + b"\x55\xaa")
            host("mke2fs", "-q", "-t", fs, "-b", 4096, "-F", "-d", root, self.plain, f"{size - self.offset // MIB - 1}M")
            self.plain.write_bytes(table.read_bytes() + self.plain.read_bytes())
        self.crypt("encrypt", self.plain, directory / "cipher")
        host("dd", f"if={directory / 'cipher'}", f"of={self.image}", "bs=1M", f"seek={self.offset // MIB}", "conv=notrunc", "status=none")

    def crypt(self, how, source, target):
        host("objs/test-luks", how, source, target, self.key, self.sector)

    def check(self, files):
        """The state on the disk: no damage, and the files that the guest wrote."""
        host("dd", f"if={self.image}", f"of={self.directory / 'cipher'}", "bs=1M", f"skip={self.offset // MIB}", "status=none")
        self.crypt("decrypt", self.directory / "cipher", self.plain)
        check_fs(self.plain, files, self.directory)


def check_fs(plain, files, directory):
    r = subprocess.run(["e2fsck", "-fn", str(plain)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        raise RuntimeError(f"{plain}: e2fsck: {r.stdout.decode()}")
    for name, data in files.items():
        out = directory / "out"
        out.unlink(missing_ok=True)
        host("debugfs", "-R", f"dump {name} {out}", plain, stderr=subprocess.DEVNULL)
        if out.read_bytes() != data:
            raise RuntimeError(f"{plain}: {name} differs")


class Guest:
    def __init__(self, disks, memory, monitor):
        args = ["qemu-system-x86_64", "-machine", "pc", "-smp", "4", "-m", memory, "-display", "none", "-serial", "stdio", "-monitor", f"unix:{monitor},server=on,wait=off",
                "-no-reboot", "-kernel", "build/x86_64-efi/krnl.bzImage", "-append", "", "-net", "none", "-device", "ich9-ahci,id=ahci,addr=8"] # the last one on virtio-blk, whose driver does not tell the size
        for i, disk in enumerate(disks):
            args += ["-drive", f"file={disk},format=raw,if=none,id=hd{i},cache=unsafe", "-device",
                     f"ide-hd,drive=hd{i},bus=ahci.{i}" if i < len(disks) - 1 else f"virtio-blk-pci,drive=hd{i},disable-modern=on,addr=9"]
        if os.access("/dev/kvm", os.W_OK):
            args += ["-accel", "kvm", "-cpu", "host"]
        args += ["-device", "qemu-xhci,id=usb"]
        self.vm = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.console = RivrConsole(self.vm)
        self.console.mount_disk("/dev/blk0")
        self.monitor = socket.socket(socket.AF_UNIX)
        self.monitor.connect(str(monitor))

    def hmp(self, *commands):
        for c in commands:
            self.monitor.sendall(c.encode() + b"\n")
            time.sleep(0.3)

    def wait_for(self, line, status=0, timeout=20):
        end = time.monotonic() + timeout
        while self.console.command(line) and self.console.status() != status:
            if time.monotonic() > end:
                raise RuntimeError(f"{line}: not with status {status} after {timeout} s")
            time.sleep(0.3)

    def run(self, line, *expected, status=0, timeout=60):
        out = self.console.command(line, timeout)[1].decode(errors="replace") # with the log, as "blk1: ..." is also in our messages
        actual = self.console.status()
        if status is not None and actual != status:
            raise RuntimeError(f"{line}: status {actual}: {out}")
        for token in expected:
            if token not in out:
                raise RuntimeError(f"{line}: missing {token!r} in {out}")
        return out

    def stop(self):
        self.vm.terminate()
        self.vm.wait(timeout=10)


def test(directory, large):
    (directory / "pass").write_bytes(b"correct horse")
    fast = ("--pbkdf-force-iterations", 4, "--pbkdf-memory", 65536, "--pbkdf-parallel", 4)
    volumes = [Volume(directory, "id512", 48, 512, "ext4", "--type", "luks2", "--pbkdf", "argon2id", "--sector-size", 512, *fast),
               Volume(directory, "i4096", 48, 4096, "ext4", "--type", "luks2", "--pbkdf", "argon2i", "--sector-size", 4096, *fast),
               Volume(directory, "one", 24, 512, "ext2", "--type", "luks1", "--pbkdf-force-iterations", 20000, "--hash", "sha256")]
    stick = Volume(directory, "stick", 24, 512, "ext2", "--type", "luks2", "--pbkdf", "argon2id", "--sector-size", 512, *fast, parted=True)
    root = directory / "root"
    for d in ("bin", "tmp", "mnt"):
        (root / d).mkdir(parents=True)
    for tool in TOOLS:
        shutil.copy(f"build/x86_64/user/ext2_{tool}.elf", root / "bin" / tool)
    (root / "pass").write_bytes(b"correct horse")
    (root / "new").write_bytes(os.urandom(2 * MIB + 77))
    new = (root / "new").read_bytes()
    system, blank = directory / "system.img", directory / "blank.img"
    host("mke2fs", "-q", "-t", "ext2", "-F", "-d", root, system, "48M")
    with open(blank, "wb") as f:
        f.truncate(300 * MIB)

    guest = Guest([system, blank] + [v.image for v in volumes], "3G", directory / "monitor")
    try:
        for i, v in enumerate(volumes):
            device = f"/dev/blk{i + 2}"
            guest.run(f"luks dump {device}", "aes-xts-plain64", "512 bits", f"at {v.offset}", f"sectors of {v.sector}", "slot 0")
            out = guest.run(f"(echo wrong | luks open {device} {v.name})", "no key slot for this passphrase", status=1)
            guest.run(f"(echo correct horse | luks open {device} {v.name})")
            guest.run(f"luks open -k /ext2/pass {device} other", "in use", status=1)
            guest.run(f"(echo mount /dev/mapper/{v.name} /{v.name} rw > /proc/svc)")
            guest.run(f"shasum -a 256 /{v.name}/random", hashlib.sha256(v.data).hexdigest())
            guest.run(f"cp /ext2/new /{v.name}/new")
            guest.run(f"cmp /ext2/new /{v.name}/new")
            guest.run(f"luks close {v.name}", "in use", status=1)
            guest.run(f"(echo umount /{v.name} > /proc/svc)")
            guest.run(f"luks close {v.name}")
            guest.run(f"cat /dev/mapper/{v.name}", status=1)
            guest.run(f"luks close {v.name}", "no such volume", status=1)
            passed(f"{v.name}: opened, read, written, closed")
        guest.run("luks dump /dev/blk0", "no LUKS volume", status=1)

        device = "/dev/blk1"
        guest.run(f"luks format -y -k /ext2/pass -m 64 {device}", timeout=120)
        guest.run(f"luks open -k /ext2/pass {device} made")
        guest.run("luks open -k /ext2/pass /dev/blk2 made", "there is a volume of that name", status=1)
        guest.run("luks open -k /ext2/pass /dev/blk2 a/b", "not valid", status=1)
        guest.run("mkfs.ext2 -q -F /dev/mapper/made 284M", timeout=60)
        guest.run("(echo mount /dev/mapper/made /made rw > /proc/svc)")
        guest.run("cp /ext2/new /made/new")
        guest.run("(echo umount /made > /proc/svc)")
        guest.run("luks close made")
        passed("made in the guest: format, open, mkfs, mount")

        guest.hmp(f"drive_add 0 file={stick.image},format=raw,if=none,id=stick", "device_add usb-storage,id=dev,bus=usb.0,drive=stick")
        guest.wait_for("test -e /dev/blk5")
        guest.run("luks open -k /ext2/pass /dev/blk5 stick")
        guest.wait_for("test -e /dev/blk6p1")
        guest.run("(echo mount /dev/blk6p1 /stick > /proc/svc)")
        guest.run("shasum -a 256 /stick/random", hashlib.sha256(stick.data).hexdigest())
        guest.run("luks close stick", "in use", status=1)
        guest.run("(echo umount /stick > /proc/svc)")
        guest.run("(echo detach blk5 > /dev/blk0.ctl)", status=None)
        guest.run("test -e /dev/mapper/stick") # not detached, as it is in use
        guest.hmp("device_del dev")
        guest.wait_for("test -e /dev/mapper/stick", status=1)
        guest.run("luks close stick", "no such volume", status=1)
        guest.run("luks open -k /ext2/pass /dev/blk2 stick")
        guest.run("luks close stick")
        passed("a USB disk with partitions in the volume, which ends when the disk is pulled out")
        if large:
            guest.run(f"luks format -y -k /ext2/pass -m 1024 -t 4 {device}", timeout=180)
            start = time.monotonic()
            guest.run(f"luks open -k /ext2/pass {device} large", timeout=180)
            passed(f"a key slot of 1 GiB, 4 passes, opened in {time.monotonic() - start:.1f} s")
            guest.run("luks close large")
    finally:
        guest.stop()

    for v in volumes:
        v.check({"/random": v.data, "/new": new})
        passed(f"{v.name}: decrypted by OpenSSL, e2fsck finds no damage, both files are right")
    if not large:
        cs = ("--disable-locks", "--key-file", directory / "pass")
        host("cryptsetup", "open", "--test-passphrase", *cs, blank)
        key = directory / "made.key"
        host("cryptsetup", "luksDump", "--batch-mode", "--dump-volume-key", "--volume-key-file", key, *cs, blank)
        host("dd", f"if={blank}", f"of={directory / 'cipher'}", "bs=1M", "skip=16", "count=140", "status=none")
        host("objs/test-luks", "decrypt", directory / "cipher", directory / "made.plain", key, 4096)
        host("truncate", "-s", "284M", directory / "made.plain")
        r = subprocess.run(["debugfs", "-R", f"dump /new {directory / 'out'}", str(directory / "made.plain")], stderr=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        if r.returncode or (directory / "out").read_bytes() != new:
            raise RuntimeError("the file on the volume of the guest differs")
        passed("made in the guest: cryptsetup opens it, the file is right")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--large", action="store_true", help="also time a key slot of 1 GiB")
    options = parser.parse_args()
    os.chdir(Path(__file__).resolve().parent.parent)
    Path("tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir="tmp") as where:
        test(Path(where), options.large)
