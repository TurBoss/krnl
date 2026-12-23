#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Symbolic links and large directories on squashfs, UDF, HFS+, btrfs and ISO 9660 mounted read only: Linux and the tools write
the volumes, an x86_64 guest reads them.

Needs make INTERACTIVE=1, the ext2_* programs of test-users.py and those in PROGRAMS below, mksquashfs, mkudffs,
mkfs.hfsplus, mkfs.btrfs, xorriso, a static C library and the kernel of the host with its modules. usage: test-readonly-links.py
"""
import importlib
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

users = importlib.import_module("test-users")
PROGRAMS = ["find", "test", "wc"]
MODULES = ["udf", "btrfs", "nls_utf8", "hfsplus", "exfat", "virtio_blk", "virtio_pci"]


def modules_in_order(modules):
    """The files of modules, each one behind those that it needs"""
    base = Path("/lib/modules") / platform.release()
    needs = {}
    for line in (base / "modules.dep").read_text().splitlines():
        name, _, rest = line.partition(":")
        needs[Path(name).name.split(".")[0].replace("-", "_")] = [base / name] + [base / n for n in rest.split()]
    order = []
    for module in modules:
        for path in reversed(needs.get(module, [])):  # none: it is built in
            if path not in order:
                order.append(path)
    return order


def fill_with_linux(work, volumes, action="fill", seed=1):
    """Fills the volumes, or does with them what else linux-fill.c can do."""
    root = Path(tempfile.mkdtemp(prefix=f"initramfs-{action}-", dir=work))
    subprocess.run(["cc", "-O1", "-static", "-o", root / "init", "scripts/linux-fill.c"], check=True)
    for i, module in enumerate(modules_in_order(MODULES)):
        shutil.copy(module, root / f"{i}.ko")
    names = "\n".join(p.name for p in root.iterdir())
    with open(root.with_suffix(".cpio"), "wb") as out:
        subprocess.run(["cpio", "-o", "-H", "newc", "--quiet"], input=names.encode(), stdout=out, cwd=root, check=True)
    args = ["qemu-system-x86_64", "-nodefaults", "-display", "none", "-serial", "stdio", "-no-reboot", "-m", "256M", "-smp", "2",
            "-kernel", f"/boot/vmlinuz-{platform.release()}", "-initrd", root.with_suffix(".cpio")]
    line = f"console=ttyS0 loglevel=5 panic=-1 seed={seed}"
    for i, (fstype, image) in enumerate(volumes):
        args += ["-drive", f"file={image},format=raw,if=none,id=v{i}", "-device", f"virtio-blk-pci,drive=v{i}"]
        line += f" {action}=/dev/vd{chr(ord('a') + i)}:{fstype}"
    if os.access("/dev/kvm", os.W_OK):
        args += ["-accel", "kvm", "-cpu", "host"]
    out = subprocess.run(args + ["-append", line], stdin=subprocess.DEVNULL, capture_output=True, text=True, errors="replace", timeout=60).stdout
    if "fill: done" not in out:
        sys.exit(f"Linux did not {action} the volumes:\n{out[-3000:]}")
    complaints = [c for c in re.findall(r"BTRFS (?:warning|error|critical).*", out) if "space cache v1 is being deprecated" not in c]
    if complaints:
        sys.exit("Linux complains:\n" + "\n".join(complaints[:20]))
    return out


def make_volumes(work):
    udf, hfs, squash = work / "udf.img", work / "hfs.img", work / "squash.img"
    for image in (udf, hfs):
        image.touch()
        os.truncate(image, 32 << 20)
    subprocess.run([users.tool("mkudffs"), "--blocksize=2048", udf], check=True, capture_output=True)
    subprocess.run([users.tool("mkfs.hfsplus"), hfs], check=True, capture_output=True)
    fill_with_linux(work, [("udf", udf), ("hfsplus", hfs)])

    tree = work / "tree"
    (tree / "d").mkdir(parents=True)
    (tree / "d/f").write_text("in squashfs\n")
    os.utime(tree / "d/f", (1700000000, 1700000000))
    (tree / "d/grün €").write_text("not ASCII\n")
    (tree / "private").write_text("of ann\n")
    users.make_many(tree / "many")
    links = {"rel": "d/f", "dir": "d", "abs": "/home/ann/public", "up": "../home/ann/public", "tmp": "/tmp", "root": "/", "loop": "loop",
             "nowhere": "nothing", "secret": "private", "twice": "dir/../rel", "far": "./" * 300 + "d/f", "utf8": "d/grün €"}
    for name, target in links.items():
        (tree / name).symlink_to(target)
    subprocess.run([users.tool("mksquashfs"), tree, squash, "-quiet", "-no-progress", "-p", "private m 600 1000 100"],
                   check=True, capture_output=True)
    (tree / "d/f").write_text("in btrfs\n")
    os.utime(tree / "d/f", (1700000000, 1700000000))
    btrfs = work / "btrfs.img"
    btrfs.touch()
    os.truncate(btrfs, 128 << 20)
    subprocess.run([users.tool("mkfs.btrfs"), "-q", "-r", tree, btrfs], check=True, capture_output=True)
    (tree / "d/f").write_text("in iso9660\n")
    os.utime(tree / "d/f", (1700000000, 1700000000))
    iso = work / "iso.img"
    subprocess.run([users.tool("xorriso"), "-outdev", iso, "-map", tree, "/", "-chmod", "0600", "/private", "--",
                    "-chown", "1000", "/private", "--", "-chgrp", "100", "/private", "--"], check=True, capture_output=True)
    return [("squashfs", squash), ("udf", udf), ("hfsplus", hfs), ("btrfs", btrfs), ("iso9660", iso)], links


def test_volume(g, fstype, links):
    at = f"/{fstype}"
    for name, target in links.items():
        if target.isascii():  # the console takes no other characters
            g.check(f'test "$(readlink {at}/{name})" = "{target}" && echo same', True, "same")
        g.check(f"stat {at}/{name}", True, "ymbolic link")
        g.check(f"stat {at}/{name}", True, f"Size: {len(target.encode())}")
    g.check(f"find {at} -type l | wc -l", True, str(len(links)))
    for path in ("d/f", "rel", "dir/f", "twice", "far", "root/" + fstype + "/rel"):
        g.check(f"cat {at}/{path}", True, f"in {fstype}")
    g.check(f"stat -L {at}/rel", True, "egular file")
    g.check(f"stat -L {at}/rel", True, "2023-11-14")
    if fstype != "hfsplus":  # hfs-srv finds only ASCII names
        g.check(f"cat {at}/utf8", True, "not ASCII")
    g.check_many(f"{at}/many")
    # Into other mounts and back
    g.check(f"cat {at}/abs", True, "for all")
    g.check(f"cat {at}/up", True, "for all")
    g.check(f"ln -s {at}/rel /tmp/{fstype}; cat /tmp/{fstype}", True, f"in {fstype}")
    g.check(f"cd {at}/dir && cat f; cd /", True, f"in {fstype}")
    for path in ("loop", "nowhere"):
        g.check(f"cat {at}/{path}", False)
    # Changes: possible only where a link leads to
    g.check(f"echo new > {at}/tmp/new && cat /tmp/new", True, "new")
    g.check(f"mkdir {at}/tmp/sub && mv {at}/tmp/new {at}/tmp/sub/moved && cat /tmp/sub/moved", True, "new")
    g.check(f"mv {at}/tmp/sub/moved {at}/abs2", False)
    g.check(f"cp {at}/rel {at}/tmp/copy && cat /tmp/copy", True, f"in {fstype}")
    g.check(f"rm {at}/tmp/copy {at}/tmp/sub/moved && rm -r {at}/tmp/sub && ls /tmp/sub", False)
    for change in (f"echo x > {at}/rel", f"echo x > {at}/made", f"mkdir {at}/made", f"rm {at}/rel", f"rm {at}/d/f", f"mv {at}/rel {at}/other",
                   f"ln -s x {at}/made", f"chmod 777 {at}/d/f"):
        g.check(change, False)
    g.check(f"cat {at}/rel", True, f"in {fstype}")
    g.check(f"readlink {at}/d/f", False)
    if fstype == "btrfs":  # its files belong to whoever runs this
        return
    # Permissions; anybody may see the attributes
    g.user("ann", f"cat {at}/secret", True, "of ann")
    g.user("bob", f"cat {at}/secret", False, "Permission denied")
    g.user("bob", f"stat {at}/private", True, "0600")


def main():
    users.TOOLS += [name for name in PROGRAMS]
    with tempfile.TemporaryDirectory(dir="build") as work:
        work = Path(work)
        volumes, links = make_volumes(work)
        disk = users.make_disk(work / "users", {"root": "secret-root"})
        g = users.Guest(disk, users.free_port(), [image for _, image in volumes])
        try:
            g.ready()
            for i, (fstype, _) in enumerate(volumes):
                g.check(f"echo 'mount /dev/blk{i + 1} /{fstype}' > /proc/svc; cat /proc/mounts", True, f"/{fstype} {fstype}")
                if g.run(f"ls /{fstype}/d")[1] == 0:
                    test_volume(g, fstype, links)
        finally:
            g.vm.kill()
            g.vm.wait()
    print(f"test-readonly-links: {g.passed} passed, {g.failed} failed")
    return g.failed != 0


if __name__ == "__main__":
    sys.exit(main())
