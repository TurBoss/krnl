#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""/dev and /proc as directories: types, owners, modes and times of devices, lookups that agree with the listings, and errors.

Needs make INTERACTIVE=1, the ext2_* programs of test-users.py and those in PROGRAMS below. usage: test-dev.py
"""
import importlib
import re
import sys
import tempfile
from pathlib import Path

users = importlib.import_module("test-users")
PROGRAMS = ["find", "test", "wc", "sleep", "dd", "mount"]
MACHINE = ["-machine", "q35", "-device", "qemu-xhci", "-device", "usb-tablet", "-audiodev", "none,id=a", "-device", "intel-hda",
           "-device", "hda-output,audiodev=a"]


def same_as_listed(g):
    """Each name in a listing can be looked up, with the type that the listing says."""
    out, _ = g.run("find /dev /proc | cat", 60)
    paths = set(re.findall(r"^(/(?:dev|proc)\S*)", out, re.M))
    out, _ = g.run("ls -lR /dev /proc | cat", 60)
    listed, where = {}, ""
    for line in out.splitlines():
        if m := re.match(r"(/\S*):$", line):
            where = m[1]
        elif m := re.match(r"([-bcdlps])[-rwxst]{9} .* (\S+)$", line):
            listed[f"{where}/{m[2]}"] = m[1]
    tasks = re.compile(r"/proc/\d+(/|$)|/dev/pts/|/dev/net/tcp/")  # these come and go
    missing = {p for p in paths ^ (set(listed) | {"/dev", "/proc"}) if not tasks.match(p)}
    ok = len(listed) > 200 and not missing and "No such file" not in re.sub(r".*/proc/\d+.*\n", "", out)
    g.passed, g.failed = g.passed + ok, g.failed + (not ok)
    if not ok:
        print(f"FAIL: lookups and listings differ, {len(listed)} listed: {sorted(missing)[:20]}")


def main():
    users.TOOLS += PROGRAMS
    with tempfile.TemporaryDirectory(dir="build") as work:
        g = users.Guest(users.make_disk(Path(work) / "users", {"root": "secret-root"}), users.free_port(), [], MACHINE)
        try:
            g.ready()
            for _ in range(10):  # the drivers start in the background and write into what is typed
                try:
                    if "seq" in g.run("sleep 1; ls /dev/snd")[0]:
                        break
                except RuntimeError:
                    pass
            g.check("ls /dev/snd", True, "seq")
            same_as_listed(g)
            g.check("ls -l /dev | cat", True, "crw-rw-rw- 1 root root")
            for test in ("-c /dev/null", "-c /dev/tty", "-c /dev/snd/seq", "-c /dev/net/mac", "-b /dev/blk0", "-d /dev/snd", "-d /dev/net/tcp",
                         "-d /dev/bus/pci/00:00.0", "-f /dev/bus/pci/00:00.0/vendor", "-f /proc/version", "-d /proc/1", "! -c /dev/blk0",
                         "! -f /dev/null", "! -e /dev/bus/pci/00:00.0/none", "! -e /dev/null/x", "! -e /dev/cpu/cpu99"):
                g.check(f"test {test}", True)
            g.check("ls -l /dev/blk0", True, "brw-------")
            g.check("ls -l /dev/snd/seq", True, "crw-rw---- 1 root audio")
            g.check("ls -l /proc/cmdline", True, "-r--------")
            g.check("find /dev -maxdepth 1 -type b", True, "/dev/blk0")
            # Paths through directories of the kernel, of servers and of the root file system
            g.check("cd /dev/bus/pci && cd ../../cpu/cpu0 && pwd && cat arch", True, "/dev/cpu/cpu0")
            g.check("cd /", True)
            g.check("ls -d /dev/snd/../bus /etc/../dev/net/../snd /dev/../proc/1/../version", True, "/dev/snd/../bus")
            g.check("cd /dev/null", False)
            # Nobody makes or removes files here
            for line, error in (("mkdir /dev/new", "Operation not permitted"), ("mkdir /dev/null", "File exists"), ("mkdir /dev/no/new", "No such file"),
                                ("rm /dev/null", "Operation not permitted"), ("rm /dev/blk0", "Operation not permitted"),
                                ("rm /dev/none", "No such file"), ("mv /dev/null /tmp/null", "Operation not permitted"),
                                ("ln -s null /dev/link", "Operation not permitted"), ("echo > /dev/new", "cannot open"),
                                ("chmod 600 /dev/null", "Operation not permitted")):
                g.check(line, False, error)
            g.check("echo text > /dev/null && cat /dev/null && dd if=/dev/zero of=/tmp/zero bs=1000 count=3 && wc -c /tmp/zero", True, "3000 /tmp/zero")
            # Time, owner and mode of a device, and what they are for
            g.check("su ann -c 'cat /dev/snd/seq'", False)
            g.check("su bob -c 'cat /dev/snd/seq'", True)
            g.check("su ann -c 'chmod 666 /dev/snd/seq'", False, "Operation not permitted")
            g.check("chmod 604 /dev/snd/seq && su ann -c 'cat /dev/snd/seq'", True)
            g.check("chmod 600 /dev/snd/seq && chown ann /dev/snd/seq && su ann -c 'cat /dev/snd/seq && chmod 400 /dev/snd/seq'", True)
            g.check("touch /dev/snd/seq /tmp/zero && ls -l /dev/snd/seq", True, "cr-------- 1 ann")
            g.check("stat /tmp/zero", True, "Modify: 20")
            g.check("stat /dev/snd/seq", True, "Modify: 20")
            for path in ("/dev/klog", "/dev/power", "/dev/blk0", "/proc/cmdline", "/proc/1/status"):
                g.check(f"su ann -c 'cat {path}'", False)
            g.check("su ann -c 'cat /dev/bus/pci/00:00.0/vendor /proc/version && ls /dev /dev/snd'", True, "0x8086")
            # Devices are files, not mounts
            g.check("mount", True, "dev on /dev type devfs")
            out, _ = g.run("mount | cat")
            ok = "/dev/blk0" not in out and "/dev/net" in out
            g.passed, g.failed = g.passed + ok, g.failed + (not ok)
            if not ok:
                print(f"FAIL: mounts:\n{out}")
        finally:
            g.vm.kill()
            g.vm.wait()
    print(f"test-dev: {g.passed} passed, {g.failed} failed")
    return g.failed != 0


if __name__ == "__main__":
    sys.exit(main())
